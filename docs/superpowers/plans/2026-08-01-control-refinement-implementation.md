# Control Refinement Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use `superpowers:executing-plans` to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the fixed-size `CONTROL` screen compact, clickable, and fully functional for persistent SARA profile selection, modifier-plus-wheel profile cycling, and input capture.

**Architecture:** `app_state` owns persistent global control settings and profile settings. `event_dispatcher` owns the Win32 hook, including capture of modifier keys that egui does not emit, and queues selected SARA profiles for the UI. `main.rs` renders a three-row grid: two compact global cards, a full-width profile library, and a balanced modules/controls row.

**Tech Stack:** Rust, eframe/egui 0.28, serde JSON, Win32 low-level keyboard/mouse hooks.

## Global Constraints

- Keep the window fixed at 740x940 and ensure the `CONTROL` screen fits without outer scrolling.
- Clamp FOV to the inclusive range 1..=90, including restored persisted values.
- All profile/module/global-setting edits persist immediately; the modules card has no apply action.
- A bind button captures the next keyboard key or mouse button, including Left Ctrl; its idle design has no `SET` caption.
- The profile-cycle trigger is one configurable modifier held with the mouse wheel.
- Cycle and direct bound profile changes show the selected profile in the lower-right Windows overlay.
- Remove the visible Reduction Mode and Pass-through controls.

---

### Task 1: Persist and validate refined controls

**Files:**
- Modify: `src/app_state.rs`
- Test: `src/app_state.rs`

**Interfaces:**
- Produces `ControlSettings { profile_cycle_bind, ads_only_enabled, ads_bind }` with defaults `Left Alt`, `true`, and `Mouse Right`.
- Produces `SavedControlState::sanitize()` to constrain legacy persisted data.

- [ ] **Step 1: Write failing state tests**

```rust
#[test]
fn sanitize_clamps_persisted_fov_and_preserves_control_defaults() {
    let mut state = SavedControlState::default();
    state.control.fov = 140.0;
    state.sanitize();
    assert_eq!(state.control.fov, 90.0);
    assert_eq!(state.control.profile_cycle_bind, "Left Alt");
    assert_eq!(state.control.ads_bind, "Mouse Right");
}
```

- [ ] **Step 2: Run the test and verify it fails because `sanitize` is absent.**

Run: `cargo test sanitize_clamps_persisted_fov_and_preserves_control_defaults`

- [ ] **Step 3: Implement the persisted fields and `sanitize`.**

- [ ] **Step 4: Run the focused test and all state tests.**

Run: `cargo test app_state::tests`

### Task 2: Hook-backed capture and SARA profile cycle

**Files:**
- Modify: `src/event_dispatcher.rs`
- Test: `src/event_dispatcher.rs`

**Interfaces:**
- Produces `EventDispatcher::begin_bind_capture`, `take_captured_bind`, `synchronize_runtime_controls`, and `synchronize_profile_catalog`.
- Consumes persistent control values plus the current SARA weapon list and selected weapon.

- [ ] **Step 1: Write failing hook logic tests.**

```rust
#[test]
fn cycle_wraps_profiles_in_both_directions() {
    assert_eq!(cycle_profile(&["AK47".into(), "P250".into()], "AK47", -1), Some("P250".into()));
    assert_eq!(cycle_profile(&["AK47".into(), "P250".into()], "P250", 1), Some("AK47".into()));
}
```

- [ ] **Step 2: Run the focused test and verify it fails because the cycle helper is absent.**

Run: `cargo test cycle_wraps_profiles_in_both_directions`

- [ ] **Step 3: Add Win32 hook capture before normal dispatch, modifier-plus-wheel SARA cycling, and configured ADS/crouch input state.**

- [ ] **Step 4: Run focused event-dispatcher tests.**

Run: `cargo test event_dispatcher::tests`

### Task 3: Recompose the fixed control page

**Files:**
- Modify: `src/main.rs`

**Interfaces:**
- Consumes Task 1 persisted fields and Task 2 runtime synchronization APIs.
- Produces a full-width, click-safe profile library and immediate module persistence.

- [ ] **Step 1: Render macro inputs only in the top-right card and limit the FOV input to 90.**
- [ ] **Step 2: Render the profile library full width, use empty circles for inactive cards and one filled diamond only for the selected card, and make each card’s entire non-bind area selectable.**
- [ ] **Step 3: Remove `APPLY TO ACTIVE PROFILE`; persist module changes on change.**
- [ ] **Step 4: Replace the static shortcut tiles with compact bind/behavior controls, humanizer, ADS-only + ADS bind, and a full-width Preview Notification button.**
- [ ] **Step 5: Use vertically centered left/right rows for Crouch bind and Sight; remove idle `SET` text and equalize bind font sizes.**

### Task 4: Verify behavior and visual fit

**Files:**
- Verify: `src/main.rs`, `src/app_state.rs`, `src/event_dispatcher.rs`

- [ ] **Step 1: Run `cargo test`, `cargo check`, and `cargo build`.**
- [ ] **Step 2: Launch the application at 740x940 and inspect the `CONTROL` screen.**
- [ ] **Step 3: Manually verify profile-card selection, Left Ctrl capture, profile-cycle capture, module auto-save, and the lower-right preview overlay.**
