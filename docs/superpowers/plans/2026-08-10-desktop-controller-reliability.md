# Desktop Controller Reliability Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the Windows client recover controller-confirmed Rust/Apex and input-mode changes exactly as reliably as Android, without UI oscillation or a fatal timeout after a lost event.

**Architecture:** Keep `BusInterface` as the sole transport command owner, but change confirmation from event-only to event-first with a controller-authoritative `T` fallback after 1500 ms. Add a small pure latest-intent coordinator for desktop requests, then separate a confirmed context result from its fallible settings refresh so a temporary `L`/PMFW failure cannot roll the UI back or poison the session.

**Tech Stack:** Rust 2021, `std::sync::mpsc`, `parking_lot`, eframe/egui, hidapi, serialport, existing PM1 event protocol and Cargo test suite.

## Global Constraints

- ESP32-S3 remains the only source of truth for context, profiles, binds, presets, and runtime settings.
- All control traffic continues through opaque PM1 opcodes; no Windows hooks or Raw Input are added.
- Exactly one existing reader owns HID/COM input; recovery must not create a second transport reader.
- Event confirmation budget is exactly 1500 ms before the authoritative `T` fallback.
- A confirmed context survives a failed settings refresh; one immediate refresh retry is allowed and no unbounded retry loop is introduced.
- Telegram code remains present and functionally unchanged.
- `sys_auditor` remains isolated to `pc_auditor` and `audit_viewer`.
- No anti-cheat evasion, string obfuscation, or deceptive executable naming is introduced.
- Work stays on `master` as explicitly requested by the user.

---

## File structure

- `src/port_bus.rs`: controller command acceptance, event-first confirmation, authoritative runtime fallback, and transport-level tests.
- `src/context_selection.rs`: pure latest-intent/generation coordinator with no transport or UI dependencies.
- `src/lib.rs`: exports the coordinator for deterministic integration tests.
- `src/main.rs`: desktop worker lifecycle, confirmed/degraded refresh result, UI application, and `PeriphDashboard` rename.
- `tests/test_system_hygiene.rs`: module-boundary and naming contracts for the main executable.
- `docs/superpowers/specs/2026-08-10-desktop-controller-reliability-design.md`: approved behavioral specification; no implementation edits expected.

### Task 1: Event-first confirmation with runtime fallback

**Files:**
- Modify: `src/port_bus.rs:25-35`
- Modify: `src/port_bus.rs:500-515`
- Modify: `src/port_bus.rs:614-708`
- Test: `src/port_bus.rs:1300-1450`

**Interfaces:**
- Consumes: existing `ControllerRuntimeStatus`, `ControllerEvent`, `GameId`, `InputMode`, `request_line_matching`, `subscribe_events`, and `accept_event_line`.
- Produces: `const CONTEXT_EVENT_CONFIRM_TIMEOUT: Duration`, private `ContextExpectation`, private `confirm_context_with_runtime`, and unchanged public signatures `set_active_context(...) -> Result<(), String>` and `set_input_mode(...) -> Result<(), String>`.

- [ ] **Step 1: Write failing unit tests for event success and runtime recovery**

Add tests inside `src/port_bus.rs` that call an injectable private confirmation helper:

```rust
#[test]
fn matching_event_confirms_without_runtime_fallback() {
    let mut bus = BusInterface::create_instance();
    bus.event_queue.push_back(parse_event_line(
        "PM1 EVENT boot=9 seq=1 type=runtime mode=change ctx=1 input=mouse enabled=1 streaming=0 active_b64= crouch=0 k_crouch=0 k_ads=0 phase=0 jitter=0 armor_armed=0 lmb=0 rmb=0 shift=0 e=0 space=0 w=0 keys_released=1",
    ).unwrap());
    let mut fallback_calls = 0;
    bus.confirm_context_with_runtime(
        ContextExpectation::Game(GameId::Apex),
        Duration::ZERO,
        |_| {
            fallback_calls += 1;
            panic!("matching event must avoid T fallback")
        },
    ).unwrap();
    assert_eq!(fallback_calls, 0);
}

#[test]
fn missing_event_uses_matching_runtime_as_authority() {
    let mut bus = BusInterface::create_instance();
    let mut fallback_calls = 0;
    bus.confirm_context_with_runtime(
        ContextExpectation::Game(GameId::Rust),
        Duration::ZERO,
        |_| {
            fallback_calls += 1;
            Ok(ControllerRuntimeStatus {
                game: Some(GameId::Rust),
                input_mode: Some(InputMode::Mouse),
                macro_enabled: true,
                streaming: false,
                active_profile: "AK47".to_string(),
                crouching: false,
                keyboard_crouch: false,
                keyboard_ads: false,
                kinematic_last_us: None,
                kinematic_max_us: None,
                kinematic_late_ticks: None,
                kinematic_total_ticks: None,
            })
        },
    ).unwrap();
    assert_eq!(fallback_calls, 1);
    assert_eq!(bus.authoritative_game, Some(GameId::Rust));
}
```

Add a third test returning `game: Some(GameId::Apex)` while Rust is expected and assert that the error contains `reported APEX` and `requested RUST`. Add the equivalent matching/mismatching test for `ContextExpectation::InputMode`.

- [ ] **Step 2: Run the focused tests and verify RED**

Run:

```powershell
cargo test port_bus::tests::matching_event_confirms_without_runtime_fallback -- --nocapture
cargo test port_bus::tests::missing_event_uses_matching_runtime_as_authority -- --nocapture
```

Expected: compilation fails because `ContextExpectation` and `confirm_context_with_runtime` do not exist.

- [ ] **Step 3: Implement the expectation and fallback helper**

Add:

```rust
const CONTEXT_EVENT_CONFIRM_TIMEOUT: Duration = Duration::from_millis(1500);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum ContextExpectation {
    Game(GameId),
    InputMode(InputMode),
}

impl ContextExpectation {
    fn matches_event(self, event: &ControllerEvent) -> bool {
        match self {
            Self::Game(game) => event_matches_context(event, Some(game), None),
            Self::InputMode(mode) => event_matches_context(event, None, Some(mode)),
        }
    }

    fn matches_runtime(self, runtime: &ControllerRuntimeStatus) -> bool {
        match self {
            Self::Game(game) => runtime.game == Some(game),
            Self::InputMode(mode) => runtime.input_mode == Some(mode),
        }
    }
}
```

Implement `confirm_context_with_runtime<F>` with this exact behavior:

```rust
fn confirm_context_with_runtime<F>(
    &mut self,
    expected: ContextExpectation,
    event_timeout: Duration,
    mut runtime_query: F,
) -> Result<(), String>
where
    F: FnMut(&mut Self) -> Result<ControllerRuntimeStatus, String>,
{
    let deadline = Instant::now() + event_timeout;
    loop {
        if let Some(index) = self.event_queue.iter().position(|event| expected.matches_event(event)) {
            self.event_queue.drain(..=index);
            match expected {
                ContextExpectation::Game(game) => self.authoritative_game = Some(game),
                ContextExpectation::InputMode(mode) => self.authoritative_input_mode = Some(mode),
            }
            return Ok(());
        }
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            break;
        }
        match self.receive_transport_line(remaining) {
            Ok(line) if line.starts_with("PM1 EVENT ") => self.accept_event_line(&line),
            Ok(line) if line.starts_with("PM1 ERROR") => {
                return Err(format!("Controller rejected context confirmation: {line}"));
            }
            Ok(_) => {}
            Err(error) if error == "Controller did not answer in time." => break,
            Err(error) => return Err(error),
        }
    }
    if self.event_resync_required {
        self.subscribe_events(None)?;
    }
    let runtime = runtime_query(self)?;
    if !expected.matches_runtime(&runtime) {
        return Err(format_context_mismatch(expected, &runtime));
    }
    self.authoritative_game = runtime.game.or(self.authoritative_game);
    self.authoritative_input_mode = runtime.input_mode.or(self.authoritative_input_mode);
    Ok(())
}
```

`format_context_mismatch` must include the requested and reported symbolic game or input-mode names for console diagnosis. Do not expose new human-readable wire commands.

- [ ] **Step 4: Route game and input-mode selection through the helper**

Replace both calls to `wait_for_context_event` with:

```rust
self.confirm_context_with_runtime(
    ContextExpectation::Game(game),
    CONTEXT_EVENT_CONFIRM_TIMEOUT,
    |bus| bus.runtime_status(),
)
```

and:

```rust
self.confirm_context_with_runtime(
    ContextExpectation::InputMode(mode),
    CONTEXT_EVENT_CONFIRM_TIMEOUT,
    |bus| bus.runtime_status(),
)
```

Remove `wait_for_context_event`. Preserve the `RT`/`RV` ACK checks and pre-command stale-event drain.

- [ ] **Step 5: Run the complete bus test target**

Add an ignored `direct_com_context_and_input_mode_round_trip` test beside the
existing COM11 tests. It attaches COM11, records `runtime_status`, selects the
opposite game and input mode, verifies each through a new `runtime_status`, and
restores both original values before detaching. Every early error path must
attempt restoration and detach in the same pattern used by the existing hidden
bridge round-trip tests.

Run:

```powershell
cargo test port_bus::tests -- --nocapture
```

Expected: all non-ignored bus tests pass; the new mismatch tests show deterministic errors rather than raw receive timeouts.

- [ ] **Step 6: Commit the transport recovery**

```powershell
git add -- src/port_bus.rs
git commit -m "fix(pc): recover lost context confirmations"
```

### Task 2: Latest-intent request coordinator

**Files:**
- Create: `src/context_selection.rs`
- Modify: `src/lib.rs:1-15`
- Test: `src/context_selection.rs`

**Interfaces:**
- Consumes: any `T: Copy + Eq` target such as desktop `ContextRequest`.
- Produces: `SelectionTicket<T> { generation: u64, target: T }`, `SelectionCoordinator<T>`, `request(target) -> Option<SelectionTicket<T>>`, `complete(ticket) -> Completion<T>`, and `cancel()`.

- [ ] **Step 1: Write coordinator tests first**

Create `src/context_selection.rs` with only a test module that specifies:

```rust
#[test]
fn idle_request_starts_immediately() {
    let mut state = SelectionCoordinator::new();
    let ticket = state.request("APEX").expect("first request starts");
    assert_eq!(ticket.generation, 1);
    assert_eq!(ticket.target, "APEX");
}

#[test]
fn busy_requests_keep_only_latest_intent() {
    let mut state = SelectionCoordinator::new();
    let first = state.request("APEX").unwrap();
    assert_eq!(state.request("RUST"), None);
    assert_eq!(state.request("APEX"), None);
    assert_eq!(state.request("RUST"), None);
    assert_eq!(state.complete(first), Completion::Start(SelectionTicket {
        generation: 2,
        target: "RUST",
    }));
}

#[test]
fn obsolete_completion_cannot_publish() {
    let mut state = SelectionCoordinator::new();
    let ticket = state.request("APEX").unwrap();
    state.cancel();
    assert_eq!(state.complete(ticket), Completion::Ignore);
}
```

Also test that a pending target equal to the completed target returns
`Completion::Publish` and that `cancel()` clears both in-flight and pending
intent.

- [ ] **Step 2: Run the coordinator test and verify RED**

Run:

```powershell
cargo test context_selection -- --nocapture
```

Expected: compilation fails because the coordinator types are absent.

- [ ] **Step 3: Implement the pure coordinator**

Use these public types:

```rust
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SelectionTicket<T> {
    pub generation: u64,
    pub target: T,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Completion<T> {
    Publish,
    Start(SelectionTicket<T>),
    Ignore,
}

pub struct SelectionCoordinator<T> {
    next_generation: u64,
    in_flight: Option<SelectionTicket<T>>,
    latest: Option<T>,
}
```

`request` starts only when idle; while busy it replaces `latest`. `complete`
accepts only the exact in-flight generation, starts the latest differing target
without publishing the intermediate result, publishes when no differing latest
target exists, and never allows generation zero. `cancel` invalidates the
current ticket by advancing the generation and clears both slots.

- [ ] **Step 4: Export and run tests**

Add `pub mod context_selection;` to `src/lib.rs`, then run:

```powershell
cargo test context_selection -- --nocapture
```

Expected: every coordinator test passes.

- [ ] **Step 5: Commit the coordinator**

```powershell
git add -- src/context_selection.rs src/lib.rs
git commit -m "feat(pc): coalesce context selection intent"
```

### Task 3: Separate confirmation from settings refresh in the desktop worker

**Files:**
- Modify: `src/main.rs:1-45`
- Modify: `src/main.rs:209-275`
- Modify: `src/main.rs:290-360`
- Modify: `src/main.rs:1150-1180`
- Modify: `src/main.rs:1938-2125`
- Test: `src/main.rs:2988-3160`

**Interfaces:**
- Consumes: `SelectionCoordinator<ContextRequest>`, `SelectionTicket<ContextRequest>`, `Completion`, `BusInterface::set_active_context`, `BusInterface::set_input_mode`, `load_hot_parameters`, and cached controller snapshots.
- Produces: `ContextWorkerResult`, `ContextRefresh`, one worker at a time, latest-intent handoff, and non-fatal degraded refresh state.

- [ ] **Step 1: Write failing payload and lifecycle tests**

Add tests in `src/main.rs` for these exact cases:

```rust
#[test]
fn confirmed_context_with_refresh_error_is_not_a_failed_switch() {
    let result = ContextWorkerResult {
        ticket: SelectionTicket { generation: 4, target: ContextRequest::Game(GameId::Apex) },
        refresh: ContextRefresh::Degraded {
            cached_hot_parameters: None,
            error: "Controller did not answer in time.".to_string(),
        },
    };
    assert!(result.is_confirmed());
}

#[test]
fn stale_worker_generation_does_not_change_active_game() {
    let mut dashboard = dashboard_fixture();
    let ticket = dashboard.context_selection.request(ContextRequest::Game(GameId::Apex)).unwrap();
    dashboard.context_selection.cancel();
    dashboard.apply_context_worker_result(ContextWorkerResult {
        ticket,
        refresh: ContextRefresh::Ready(ContextReadyPayload::default()),
    });
    assert_eq!(dashboard.active_game, GameId::Rust);
}
```

Add a coordinator integration test that requests Apex, then Rust while Apex is
in flight, feeds the successful Apex result, and verifies `active_game` remains
Rust while the returned next ticket targets Rust. Add a degraded-refresh test
that confirms Apex, keeps the page at Apex, records a warning, and leaves the
bus usable.

- [ ] **Step 2: Run the desktop unit tests and verify RED**

Run:

```powershell
cargo test --bin periph_manager runtime_status_tests context_payload_tests -- --nocapture
```

Expected: compilation fails because the worker result, refresh enum, and
coordinator field do not exist.

- [ ] **Step 3: Add explicit worker result types**

Replace the all-or-nothing payload contract with:

```rust
#[derive(Debug, Default, PartialEq, Eq)]
struct ContextReadyPayload {
    firmware: Option<Vec<u8>>,
    hot_parameters: BTreeMap<String, String>,
}

#[derive(Debug, PartialEq, Eq)]
enum ContextRefresh {
    Ready(ContextReadyPayload),
    Degraded {
        cached_hot_parameters: Option<BTreeMap<String, String>>,
        error: String,
    },
}

#[derive(Debug, PartialEq, Eq)]
struct ContextWorkerResult {
    ticket: SelectionTicket<ContextRequest>,
    refresh: ContextRefresh,
}

#[derive(Debug, PartialEq, Eq)]
struct ContextWorkerFailure {
    ticket: SelectionTicket<ContextRequest>,
    error: String,
}
```

The channel carries `Result<ContextWorkerResult, ContextWorkerFailure>`, where
`ContextWorkerFailure` contains the ticket and an error from the `RT`/`RV`
acceptance/confirmation phase. A refresh error must never use this failure
variant.

- [ ] **Step 4: Integrate the coordinator and one-worker rule**

Add these dashboard fields:

```rust
context_selection: SelectionCoordinator<ContextRequest>,
context_receiver: Option<Receiver<Result<ContextWorkerResult, ContextWorkerFailure>>>,
context_refresh_warning: Option<String>,
```

`request_context_change` always passes a connected request to
`context_selection.request`. If it returns a ticket, call a new
`start_context_worker(ticket)`. If it returns `None`, update the modal/inline
message to say the latest selection is queued. Do not spawn another thread.

On disconnect call `context_selection.cancel()`, clear the receiver and warning,
and retain the existing bus abort behavior.

- [ ] **Step 5: Make refresh bounded and non-fatal**

Inside the worker:

1. Perform `set_active_context` or `set_input_mode`; an error here returns
   `ContextWorkerFailure`.
2. For game selection, use the context-specific cached hot map when present.
3. When no cached map exists, call `load_hot_parameters`; on failure call it
   exactly once more through the same locked bus.
4. If both calls fail, return `ContextRefresh::Degraded` with no cache.
5. Rust PMFW uses the validated in-memory cache when present. If controller
   PMFW restore fails after context confirmation, return `Degraded` and retain
   any confirmed hot map in `cached_hot_parameters`.
6. Input-mode confirmation returns `Ready(ContextReadyPayload::default())` and
   performs no game settings refresh.

No retry uses `sleep`; the protocol request and its response determine when the
retry completes.

- [ ] **Step 6: Apply only current-generation results**

`poll_context_request` calls `context_selection.complete(result.ticket)` before
changing UI state:

- `Completion::Ignore`: log stale completion at INFO and make no UI change.
- `Completion::Start(next)`: start the next worker and do not publish the
  intermediate context.
- `Completion::Publish`: apply the confirmed target once.

Apply the same coordinator completion call to `ContextWorkerFailure`. If it
returns `Start(next)`, start the latest queued game request and suppress the
obsolete failure modal. If it returns `Publish`, retain the previous confirmed
UI state and show the command/confirmation error. If it returns `Ignore`, log
and discard the stale failure.

For `Ready`, update the context-specific cache and apply controller values as
today. For `Degraded`, set the confirmed game/input mode, reuse only the
matching context-specific controller cache if supplied, set
`context_refresh_warning`, and keep controls/session alive. Never reuse the
previous game's hot map.

Remove `pending_context_request.is_some()` as the guard that discards later
user intent. Render the in-flight target plus any latest queued target from the
coordinator. Keep the blocking overlay for unsafe settings mutations, but add
the same two Rust/Apex selector buttons to the overlay while a game selection
is active. Pressing either button calls `request_context_change`, so a second
game selection replaces the coordinator's latest intent instead of becoming a
no-op. Input-mode changes remain serialized behind the current operation.
Remove the old `pending_context_request` field completely; the coordinator is
the only source for in-flight and queued request state. Initialize it with
`SelectionCoordinator::new()` in the application constructor and test fixture.

- [ ] **Step 7: Prevent asynchronous stale context rollback**

In `apply_controller_event`, when a runtime/metadata event carries a game while
a local selection is active, update telemetry fields but do not mutate
`active_game` unless that game equals the coordinator's latest desired target.
After publication, accept only the final confirmed target from the worker;
pre-confirmation events remain transport evidence inside `BusInterface`.

Add accessor methods `in_flight_target()` and `latest_target()` to the
coordinator. Their return types are `Option<T>` and they must not expose mutable
internals.

- [ ] **Step 8: Run desktop tests**

Run:

```powershell
cargo test --bin periph_manager -- --nocapture
cargo test --lib -- --nocapture
```

Expected: all tests pass, including latest-intent, stale-generation, degraded
refresh, runtime event, and input-mode cases.

- [ ] **Step 9: Commit desktop lifecycle changes**

```powershell
git add -- src/main.rs src/context_selection.rs
git commit -m "fix(pc): keep confirmed context during refresh recovery"
```

### Task 4: Neutral dashboard naming and module-boundary contracts

**Files:**
- Modify: `src/main.rs:100-120`
- Modify: `src/main.rs:209-3300`
- Modify: `tests/test_system_hygiene.rs`

**Interfaces:**
- Consumes: existing Telegram CLI and dedicated auditor binaries.
- Produces: internal `PeriphDashboard` type and build/source tests preventing auditor inclusion in the main GUI.

- [ ] **Step 1: Add failing hygiene tests**

Append:

```rust
#[test]
fn main_gui_keeps_telegram_and_excludes_system_auditor() {
    let main = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    assert!(main.contains("mod bot_service;"));
    assert!(main.contains("mod cli_console;"));
    assert!(!main.contains("mod sys_auditor;"));
    assert!(!main.contains("#[path = \"sys_auditor.rs\"]"));
}

#[test]
fn auditor_module_is_owned_only_by_dedicated_binaries() {
    let pc = fs::read_to_string(workspace_file("src/bin/pc_auditor.rs")).unwrap();
    let viewer = fs::read_to_string(workspace_file("src/bin/audit_viewer.rs")).unwrap();
    assert!(pc.contains("mod sys_auditor;"));
    assert!(viewer.contains("mod sys_auditor;"));
}

#[test]
fn desktop_dashboard_uses_product_neutral_internal_name() {
    let main = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    assert!(main.contains("struct PeriphDashboard"));
    assert!(!main.contains("TelebotDashboard"));
}
```

- [ ] **Step 2: Run the naming test and verify RED**

Run:

```powershell
cargo test --test test_system_hygiene desktop_dashboard_uses_product_neutral_internal_name -- --nocapture
```

Expected: failure because `TelebotDashboard` still exists.

- [ ] **Step 3: Rename only the internal dashboard type**

Mechanically replace `TelebotDashboard` with `PeriphDashboard` in `src/main.rs`,
including constructors, `Drop`, `eframe::App`, helper signatures, and fixtures.
Do not rename the Cargo package, output executable, Telegram modules, CLI
commands, strings, or auditor binaries.

- [ ] **Step 4: Run hygiene and Telegram-related tests**

Run:

```powershell
cargo test --test test_system_hygiene -- --nocapture
cargo test bot_service -- --nocapture
cargo test cli_console -- --nocapture
```

Expected: hygiene tests pass; existing Telegram/CLI tests continue to pass or
the filtered command reports zero matching tests without a compile failure.

- [ ] **Step 5: Commit naming and boundary protection**

```powershell
git add -- src/main.rs tests/test_system_hygiene.rs
git commit -m "refactor(pc): clarify dashboard module boundaries"
```

### Task 5: Full regression and real-controller acceptance

**Files:**
- Modify only if a regression test exposes a defect: files named in Tasks 1-4
- Test: existing Cargo suite and ignored hardware tests in `src/port_bus.rs`

**Interfaces:**
- Consumes: completed context confirmation, coordinator, desktop worker, and hygiene contracts.
- Produces: verified release binary and real-controller evidence.

- [ ] **Step 1: Run formatting and static checks**

```powershell
cargo fmt -- --check
git diff --check
cargo check --all-targets
```

Expected: all commands exit 0.

- [ ] **Step 2: Run every automated test**

```powershell
cargo test --all-targets -- --nocapture
```

Expected: all non-ignored tests pass.

- [ ] **Step 3: Build the release desktop executable**

```powershell
cargo build --release --bin periph_manager
```

Expected: `target/release/periph_manager.exe` builds successfully; Telegram
functionality remains linked because the user explicitly required it.

- [ ] **Step 4: Run hidden-bridge context recovery on hardware**

With the RP2040 hidden bridge connected, run:

```powershell
cargo test port_bus::tests::hidden_bridge_context_switches_do_not_replay_stale_game_or_overrun_events -- --ignored --nocapture
```

Expected: repeated Primary/Secondary switching passes without `Controller did
not answer in time`, stale game replay, or event-gap overrun.

- [ ] **Step 5: Run direct COM11 checks when COM11 is available**

```powershell
cargo test port_bus::tests::direct_com_session_subscribes_to_events_without_runtime_polling -- --ignored --nocapture
cargo test port_bus::tests::direct_com_context_and_input_mode_round_trip -- --ignored --nocapture
```

Expected: both pass. If the second exact test name is absent, run
`cargo test -- --list | Select-String 'direct_com.*context|direct_com.*input'`
and execute the listed existing round-trip tests individually.

- [ ] **Step 6: Perform interactive desktop acceptance**

Open `target/release/periph_manager.exe` and verify:

1. Alternate Rust/Apex 100 times at normal speed.
2. Click the final desired game repeatedly while a switch is active.
3. Type on Bloody Naraka and move Corsair Sabre Pro continuously during ten
   switches.
4. Keep Android BLE connected and change one hot setting from each client.
5. Verify the desktop changes page once per final intent, shows controller
   values, and remains usable after a forced control-link reconnect.
6. Verify console has no repeated `Controller did not answer in time`, event
   gap storm, or stale `Apex -> Rust -> Apex -> Rust` sequence.

- [ ] **Step 7: Commit any verification-only correction and record clean state**

If Step 1-6 required a correction, repeat their affected tests and commit only
that correction:

```powershell
git add -- src/port_bus.rs src/context_selection.rs src/lib.rs src/main.rs tests/test_system_hygiene.rs
git commit -m "fix(pc): close context recovery regression"
```

Then run:

```powershell
git status --short
git log -5 --oneline
```

Expected: clean working tree and the design, plan, transport, coordinator,
desktop lifecycle, and boundary commits visible on `master`.
