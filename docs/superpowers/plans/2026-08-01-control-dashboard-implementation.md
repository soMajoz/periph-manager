# Control Dashboard Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Deliver a compact persistent control dashboard with real keyboard/mouse bind capture and per-profile modules.

**Architecture:** Persist profile configuration in `app_state`; expose bind validation there; send profile activation requests from the Win32 hook through shared configuration. Keep the UI in `main.rs`, but use bounded two-column cards and a click-safe bind button.

**Tech Stack:** Rust, eframe/egui, serde JSON, Windows low-level hooks.

## Global Constraints

- Keep the native window at 740×680.
- Do not use preset bind dropdowns.
- State is stored under `%LOCALAPPDATA%\PeripheralManager`.

### Task 1: Persistent bind model

**Files:** `src/app_state.rs`, `tests/app_state_tests.rs`

- [ ] Add failing tests for a captured bind being saved and duplicate binds being rejected.
- [ ] Implement normalized binding storage and validation.
- [ ] Run tests.

### Task 2: Global activation and capture

**Files:** `src/event_dispatcher.rs`, `src/main.rs`

- [ ] Add a failing unit test for key-to-bind normalization.
- [ ] Add hook-backed capture state and profile activation dispatch.
- [ ] Run the test suite and build.

### Task 3: Compact interface

**Files:** `src/main.rs`

- [ ] Replace in-card bind dropdowns with a capture button and capture status.
- [ ] Constrain profile cards to the right column and keep modules beneath them.
- [ ] Verify at the actual 740×680 viewport.
