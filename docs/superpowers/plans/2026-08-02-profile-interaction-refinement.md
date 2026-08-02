# Profile Interaction Refinement Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the fixed-size Control dashboard fit without an outer scrollbar and make profile selection, binding, ordering, renaming, cycle handling, and module availability work as designed.

**Architecture:** `SavedControlState` remains the persistence boundary and adds profile display names and ordered engine identifiers. `SaraScriptEngine` exposes read-only availability derived from its SARA weapon table. `EventDispatcher` consumes the saved catalogue order, while the egui view uses separate hit areas for profile selection, drag, and bind capture.

**Tech Stack:** Rust 2021, eframe/egui 0.28, serde JSON persistence, Windows low-level input hooks.

## Global Constraints

- Native window is fixed at one desktop size and Control has no outer scrollbar.
- Profile order is row-major visual order and persists in `%LOCALAPPDATA%\\PeripheralManager\\control-state.json`.
- A bind captures the next physical keyboard or mouse input; unassigned values are muted.
- All static labels are non-selectable.

---

### Task 1: Persisted profile library state

**Files:**
- Modify: `src/app_state.rs`
- Test: `src/app_state.rs`

**Interfaces:**
- Produces: `ordered_profiles`, `move_profile_before`, `rename_profile`, `profile_label`.

- [ ] Write failing tests for saved order, reordered profile, and display name.
- [ ] Run `cargo test profile_order_keeps_saved_drag_order_and_appends_new_profiles` and confirm compilation fails because the new persistence API is absent.
- [ ] Add serde-defaulted `profile_order` and `profile_names`, resolving removed entries and appending new engine profile IDs.
- [ ] Run `cargo test profile_order` and confirm the profile state tests pass.

### Task 2: SARA-driven module availability

**Files:**
- Modify: `src/sara_engine.rs`, `src/main.rs`
- Test: `src/sara_engine.rs`

**Interfaces:**
- Produces: `SaraScriptEngine::module_availability(&str) -> Option<ModuleAvailability>`.

- [ ] Write failing tests for a pistol and revolver availability set.
- [ ] Run the availability test and confirm it fails because the API is absent.
- [ ] Derive visible sight values and supported switches from the existing SARA weapon definition; reset saved selections that the current profile does not support.
- [ ] Run `cargo test module_availability` and confirm the tests pass.

### Task 3: Input state and visual hit targets

**Files:**
- Modify: `src/main.rs`, `src/event_dispatcher.rs`
- Test: `src/event_dispatcher.rs`

**Interfaces:**
- Consumes: persisted profile order from Task 1.
- Produces: raw-hook-only bind capture and a cycle catalogue in rendered order.

- [ ] Add a test showing a manually selected current profile advances relative to itself in both directions.
- [ ] Use saved ordered IDs when synchronizing the event dispatcher at startup and after every state mutation.
- [ ] Replace the profile card's overlay click response with separate selection, drag and bind hit targets, and add the rename dialog.
- [ ] Remove the stale egui-event fallback from bind capture and repaint while capturing at interactive latency.
- [ ] Run the targeted dispatcher tests and confirm they pass.

### Task 4: Fixed visual composition

**Files:**
- Modify: `src/main.rs`

- [ ] Reserve a distinct footer slot before rendering page content; let Control render directly into its fixed viewport.
- [ ] Set an exact non-resizable native size tall enough for the cards and footer.
- [ ] Align lower cards to one height; use a muted idle bind label, green connection action, hover feedback, and non-selectable labels.
- [ ] Remove the cycle-to-crouch divider, enlarge the cycle label, and only show available module controls.
- [ ] Build and visually inspect the running native app at its fixed size.
