# Memory-Only Diagnostic Console Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Add a design-consistent `CONSOLE` tab that exposes all desktop, transport, synchronization, profile, and controller diagnostics in a bounded in-memory journal.

**Architecture:** Add a focused `src/console_log.rs` module containing the bounded `Arc<Mutex<VecDeque<ConsoleEntry>>>` and filtering primitives. Pass one shared log handle into `BusInterface`, `DeviceSyncController`, and `TelebotDashboard`; render the dashboard view from snapshots only. All logging remains process-local and no file APIs are introduced.

**Tech Stack:** Rust 2021, `parking_lot::Mutex`, `std::collections::VecDeque`, egui/eframe.

## Global Constraints

- Keep the journal memory-only; never write diagnostic entries to disk.
- Preserve the existing dark dashboard cards and external scrollbar behavior.
- Keep complete protocol payloads, including profile identifiers containing spaces.
- The journal is bounded to 4096 entries and drops the oldest entry first.
- Do not change controller ownership: ESP32 remains the runtime state authority.

---

### Task 1: Memory-only journal core

**Files:**
- Create: `src/console_log.rs`
- Modify: `src/main.rs` (module declaration only)
- Test: `src/console_log.rs` unit tests

**Interfaces:**
- Produces `ConsoleLog::new()`, `ConsoleLog::push(source, kind, text)`, `ConsoleLog::snapshot()`, `ConsoleLog::clear()`, and `ConsoleLog::len()`.
- Produces `ConsoleEntry`, `ConsoleSource`, `ConsoleKind`, and `ConsoleFilter`.

- [ ] **Step 1: Write failing tests** for insertion order, 4096-entry eviction, sequence monotonicity, filtering, and clear.
- [ ] **Step 2: Run `cargo test console_log -- --nocapture` and verify the tests fail because the module is absent.
- [ ] **Step 3: Implement the bounded memory-only journal with `Instant` timestamps and `Arc<Mutex<VecDeque<_>>>`.
- [ ] **Step 4: Re-run the focused tests and then the full Rust test suite.

### Task 2: Transport and synchronization instrumentation

**Files:**
- Modify: `src/port_bus.rs`
- Modify: `src/device_sync.rs`
- Modify: `src/main.rs`
- Test: existing transport/device-sync tests plus journal assertions

**Interfaces:**
- `BusInterface::set_console_log(log: ConsoleLog)` binds the shared journal.
- `DeviceSyncController::set_console_log(log: ConsoleLog)` binds synchronization events.

- [ ] **Step 1: Add failing tests** that assert representative TX/RX and sync error events are published without changing command results.
- [ ] **Step 2: Run the focused tests and verify the new assertions fail.
- [ ] **Step 3: Log every transport request before transmission and every accepted response after parsing; log attach/detach/abort and transport faults.
- [ ] **Step 4: Log sync stages, profile queue replacement, cancellation, confirmation, archive progress, and failures.
- [ ] **Step 5: Bind one journal handle at application startup and re-run focused and full tests.

### Task 3: Console dashboard tab

**Files:**
- Modify: `src/main.rs`
- Test: `src/main.rs` UI/helper tests where practical

**Interfaces:**
- Add `DashboardPage::Console` and route it through existing navigation.
- Render the journal snapshot with `ALL/TX/RX/INFO/WARN/ERROR` filters, `CLEAR`, count, and auto-scroll.

- [ ] **Step 1: Add a failing page-routing/render helper test for the new page and filter behavior.
- [ ] **Step 2: Implement the page using existing card/frame constants and the external scrollbar helper; never resize the window.
- [ ] **Step 3: Request repaint while the console is visible so new entries appear promptly.
- [ ] **Step 4: Run UI/unit tests and manually inspect the rendered tab at the current window size.

### Task 4: Memory-only verification and release build

**Files:**
- Modify: `tests/test_system_hygiene.rs` or add a focused test if needed
- Modify: `docs/superpowers/specs/2026-08-06-memory-console-design.md` only if implementation details require clarification

- [ ] **Step 1: Add a regression assertion that console operations do not create diagnostic files or directories.
- [ ] **Step 2: Run `cargo test --all-targets -- --nocapture`.
- [ ] **Step 3: Build `cargo build --release` and verify the release executable path.
- [ ] **Step 4: Launch the release app and manually verify that TX/RX/profile/sync entries appear and `CLEAR` only clears RAM.

