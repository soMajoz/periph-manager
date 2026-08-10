# Apex Action Engine Correction Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make every Apex action reproduce the approved controller-side behavior reliably, expose all effective bindings/settings to Android and desktop, and preserve zero-loss physical input at 1000 Hz.

**Architecture:** A shared fixed catalog defines all seventeen Apex fields and defaults. ESP32 uses one deadline-driven action engine; jitter is merged into the physical mouse report, while low-rate armor mouse/click steps and complete generated keyboard states are scheduled independently. RP2040 remains a passive G502-compatible output bridge, and both clients continue consuming the existing neutral `c1.fXX` protocol.

**Tech Stack:** ESP-IDF 5.5.5 C++11, native C/C++ CMake tests, FreeRTOS queues, TinyUSB RP2040 bridge, Rust 2021 desktop tests, Kotlin/JUnit Android transport tests, PM1 over COM11/USB/BLE.

## Global Constraints

- ESP32-S3 is the sole authority for Apex settings, effective defaults, bindings, action state, and scheduling.
- Physical mouse and keyboard passthrough always has higher priority than generated output.
- No HID callback or runtime tick may sleep, allocate dynamically, access flash, or wait for PM1/transport I/O.
- Jitter may not create a second output report for each physical 1000 Hz mouse report.
- Preserve RP2040 VID/PID, serial generation, G502 presentation, MI_00, MI_01, keyboard interfaces, and all packet formats.
- Preserve neutral host commands and fields (`c1.f06..c1.f22`); do not put game or function names on the PM1 wire.
- Do not add Windows hooks, Raw Input, cursor inspection, or phone/desktop-owned runtime state.
- Every cancellation, disconnect, reset, and Apex context exit publishes neutral generated keyboard and mouse-button state without releasing physical keys/buttons.
- Delete superseded implementation branches and unused code before completion.
- Implementation is performed inline on `master`; no worktree or subagent is required for this approved correction.

---

### Task 1: Establish one executable Apex parameter/default catalog

**Files:**
- Create: `firmware/common/apex_parameters.h`
- Create: `firmware/common/apex_parameters.c`
- Create: `firmware/common/tests/test_apex_parameters.c`
- Modify: `firmware/common/CMakeLists.txt`
- Modify: `firmware/esp32s3_controller/main/CMakeLists.txt`
- Modify: `firmware/esp32s3_controller/main/apex_runtime.cpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`

**Interfaces:**
- Produces `apex_parameter_definition_t { uint16_t field_id; const char *storage_key; const char *default_value; }`.
- Produces `size_t apex_parameter_count(void)`.
- Produces `const apex_parameter_definition_t *apex_parameter_at(size_t index)`.
- Produces `const apex_parameter_definition_t *apex_parameter_find(uint16_t field_id)`.
- `state_protocol.cpp` consumes the catalog for neutral-key decoding, runtime restore, and complete effective `L` replies.
- `apex_runtime_reset()` consumes the same defaults, so UI-visible and runtime values cannot diverge.

- [ ] **Step 1: Write the failing native catalog test**

Name the break: deleting a field, changing a controller default, or mapping a neutral field to the wrong storage key must fail before firmware can hide a binding from Android.

```c
static void test_complete_effective_catalog(void)
{
    assert(apex_parameter_count() == 17);
    const apex_parameter_definition_t *first = apex_parameter_find(6);
    const apex_parameter_definition_t *x1 = apex_parameter_find(12);
    const apex_parameter_definition_t *wheel = apex_parameter_find(20);
    const apex_parameter_definition_t *resolution = apex_parameter_find(22);
    assert(first != NULL && strcmp(first->default_value, "1") == 0);
    assert(x1 != NULL && strcmp(x1->default_value, "Mouse 4") == 0);
    assert(wheel != NULL && strcmp(wheel->default_value, "Wheel Up") == 0);
    assert(resolution != NULL && strcmp(resolution->default_value, "1920x1080") == 0);
    assert(apex_parameter_find(5) == NULL);
    assert(apex_parameter_find(23) == NULL);
}
```

- [ ] **Step 2: Run the focused native test and verify RED**

Run:

```powershell
cmake -S firmware/common -B firmware/common/build
cmake --build firmware/common/build --target test_apex_parameters
```

Expected: configure/build fails because `apex_parameters.h`, its implementation, and the target do not exist.

- [ ] **Step 3: Implement the fixed catalog and consume it from runtime/protocol**

Add a C-compatible table with literal entries for fields 6 through 22 and the approved defaults. Replace `APEX_PARAMETER_KEYS` and the Apex branch of the decoder switch with catalog lookup.

Add a local protocol helper with this contract:

```cpp
bool apex_effective_parameter(const apex_parameter_definition_t &definition,
                              char *output, size_t output_size)
{
    if (hot_parameter_string(definition.storage_key, output, output_size)) return true;
    const size_t length = strlen(definition.default_value);
    if (length >= output_size) return false;
    memcpy(output, definition.default_value, length + 1);
    return true;
}
```

Use it in `apply_runtime_parameters()` and `send_hot_params()`. In Apex context, `PM1 PARAMS` must always announce 17 and emit `c1.f06` through `c1.f22`, with stored values overriding only their matching defaults. Do not persist missing defaults merely to make them visible.

- [ ] **Step 4: Run native tests and verify GREEN**

Run:

```powershell
cmake --build firmware/common/build --target test_apex_parameters test_apex_runtime
ctest --test-dir firmware/common/build --output-on-failure -R "apex_parameters|apex_runtime"
```

Expected: both native targets pass; the literal catalog contains exactly 17 unique, ascending field IDs.

- [ ] **Step 5: Commit the effective parameter contract**

```powershell
git add firmware/common/apex_parameters.h firmware/common/apex_parameters.c firmware/common/tests/test_apex_parameters.c firmware/common/CMakeLists.txt firmware/esp32s3_controller/main/CMakeLists.txt firmware/esp32s3_controller/main/apex_runtime.cpp firmware/esp32s3_controller/main/state_protocol.cpp
git commit -m "fix(apex): expose complete controller defaults"
```

### Task 2: Replace keyboard phases with a deadline-driven prioritized scheduler

**Files:**
- Modify: `firmware/esp32s3_controller/main/apex_runtime.hpp`
- Modify: `firmware/esp32s3_controller/main/apex_runtime.cpp`
- Rewrite: `firmware/common/tests/test_apex_runtime.cpp`
- Remove if no longer consumed: `firmware/esp32s3_controller/test/apex_runtime_vectors.json`

**Interfaces:**
- Replace timestamp-free trigger APIs with:

```cpp
void apex_runtime_on_keyboard_binding(uint16_t bind_id, bool pressed, int64_t now_us);
void apex_runtime_on_physical_keyboard_binding(const char *label, bool pressed, int64_t now_us);
void apex_runtime_tick(int64_t now_us);
bool apex_runtime_take_keyboard_report(uint8_t report[8]);
```

- Keep `ApexRuntimeSnapshot` as the controller event mirror.
- Produce complete eight-byte generated keyboard states only; `main.cpp` continues merging them with the independent physical layer.

- [ ] **Step 1: Replace the existing one-case test with failing behavioral timelines**

Name the breaks: a held action stopping after one cycle, quick rope triggering on release, superglide reordering an edge, a higher-priority action being overwritten, or cancellation failing to emit neutral must each fail an executable test.

Use hand-derived literal reports and timestamps. The test file must include these cases:

```cpp
static void test_repeated_e_runs_until_bind_release();
static void test_movement_sequence_repeats_while_held();
static void test_superglide_orders_space_c_and_neutral();
static void test_quick_rope_triggers_once_on_shift_e_press();
static void test_one_shot_preempts_and_held_action_resumes();
static void test_context_reset_releases_generated_keys();
```

For example, the quick-rope test must press bind 5 (shift), press bind 6 (interact), consume three to six complete Space down/up pairs, release interact, and prove that no second rope sequence appears without a new interact press.

- [ ] **Step 2: Run the native runtime target and verify RED**

Run:

```powershell
cmake --build firmware/common/build --target test_apex_runtime
ctest --test-dir firmware/common/build --output-on-failure -R apex_runtime
```

Expected: FAIL because current X2 is one-shot and current rope logic starts on interact release with a Shift+E report instead of Space taps.

- [ ] **Step 3: Implement the scheduler with one observable edge per tick**

Use a fixed state object containing held trigger bits, active action, action step, deterministic cadence index, next deadline, and the current complete generated report. Keep the exact priority order from the design.

The scheduler must:

- advance at most one generated keyboard edge per `apex_runtime_tick()` call;
- hold each down/up state across at least one ESP-to-RP/USB observation window;
- neutralize before preemption;
- coalesce repeated reports for an already-held physical bind;
- resume held X1/X2 only after a higher-priority one-shot completes;
- stop X1/X2 immediately on physical release;
- use bounded cadence tables within the reference ranges rather than unbounded randomness.

Remove the JSON vectors once no production or executable test consumes them. Remove obsolete `phase_step` branches and compatibility wrappers rather than leaving two schedulers.

- [ ] **Step 4: Run mutation-oriented native checks and verify GREEN**

Run:

```powershell
cmake --build firmware/common/build --target test_apex_runtime
ctest --test-dir firmware/common/build --output-on-failure -R apex_runtime
```

Expected: PASS. Manually verify that changing the rope trigger from press to release, reducing movement W taps below three, or removing a final neutral report makes a named test fail.

- [ ] **Step 5: Commit the keyboard action scheduler**

```powershell
git add firmware/esp32s3_controller/main/apex_runtime.hpp firmware/esp32s3_controller/main/apex_runtime.cpp firmware/common/tests/test_apex_runtime.cpp firmware/esp32s3_controller/test/apex_runtime_vectors.json
git commit -m "fix(apex): schedule keyboard actions by deadline"
```

### Task 3: Merge jitter and implement cancellable armor mouse output

**Files:**
- Modify: `firmware/esp32s3_controller/main/apex_runtime.hpp`
- Modify: `firmware/esp32s3_controller/main/apex_runtime.cpp`
- Modify: `firmware/common/tests/test_apex_runtime.cpp`
- Modify: `firmware/esp32s3_controller/main/main.cpp`

**Interfaces:**
- Add:

```cpp
struct ApexMouseOutput {
    int16_t x;
    int16_t y;
    uint8_t generated_buttons;
};

void apex_runtime_on_mouse_report(uint8_t buttons, int32_t dx, int32_t dy,
                                  int8_t wheel, int64_t now_us,
                                  int16_t *overlay_x, int16_t *overlay_y);
bool apex_runtime_take_scheduled_mouse_output(int64_t now_us,
                                              ApexMouseOutput *output);
```

- Jitter is returned only through `overlay_x/overlay_y` for the current physical report.
- Armor uses `apex_runtime_take_scheduled_mouse_output()` because its four moves and click edges occur without matching physical reports.
- `main.cpp` ORs `generated_buttons` with current physical buttons and uses saturating addition for the jitter overlay.

- [ ] **Step 1: Add failing jitter and armor behavioral tests**

Name the breaks: producing an extra jitter frame, using amplitude one, failing the both-button gate, interpreting report count as milliseconds, wrong armor coordinates/scaling, or failing to release a generated click on cancellation must each fail.

Add these executable cases with literal expected outputs:

```cpp
static void test_jitter_requires_master_toggle_lmb_and_rmb();
static void test_jitter_merges_bounded_outward_return_deltas();
static void test_1000_physical_reports_never_create_1001_jitter_reports();
static void test_armor_requires_real_elapsed_idle_window();
static void test_armor_1080p_emits_four_moves_clicks_and_tab();
static void test_armor_1440p_scales_each_move_by_four_thirds();
static void test_physical_motion_cancels_armor_and_releases_click();
```

The 1080p fixture independently expects moves `(-580,14)`, `(0,58)`, `(0,108)`, `(0,102)`. The 1440p fixture independently expects the rounded results of multiplying each component by `4/3`; it must not call a production scaling helper to build expectations.

- [ ] **Step 2: Run native runtime tests and verify RED**

Run:

```powershell
cmake --build firmware/common/build --target test_apex_runtime
ctest --test-dir firmware/common/build --output-on-failure -R apex_runtime
```

Expected: FAIL because current jitter exposes a pending second report, armor produces only an `E` keyboard phase, and idle is counted in reports.

- [ ] **Step 3: Implement merged jitter, armor deadlines, and physical arbitration**

Track `last_nonzero_mouse_us` and use `c1.f21 * 1000` as a real elapsed-time gate. Jitter uses bounded 3..5 pixel outward/return cadence with 1..4 ms deadlines and initial bounded downward compensation, clears pending overlay when LMB or RMB releases, and never enters the scheduled mouse-output path.

Armor toggles on bind 4, starts on bind 6 release after the 10 ms initial delay, and schedules exactly four movement states, four click-down/click-up pairs, then a Tab down/up through the generated keyboard scheduler. Scale each delta for `2560x1440` with integer arithmetic equivalent to `round(delta * 4 / 3)`. A non-zero physical delta after armor starts cancels it and schedules a generated button release before any later action.

In `main.cpp`, change physical report processing to:

```cpp
int16_t overlay_x = 0;
int16_t overlay_y = 0;
apex_runtime_on_mouse_report(event.buttons, event.x, event.y,
                             static_cast<int8_t>(event.wheel),
                             event.received_us, &overlay_x, &overlay_y);
event.x = saturating_add_int32_int16(event.x, overlay_x);
event.y = saturating_add_int32_int16(event.y, overlay_y);
```

Drain at most one due armor output per mouse-task iteration after physical queues are empty. Preserve physical buttons with `current_physical_buttons | output.generated_buttons`. Do not route jitter through the old `apex_runtime_take_mouse_delta()`; delete that obsolete API and state.

- [ ] **Step 4: Build native, RP2040, and ESP32 targets and verify GREEN**

Run:

```powershell
cmake --build firmware/common/build
ctest --test-dir firmware/common/build --output-on-failure
cmake --build firmware/rp2040_mouse_bridge/build
$env:IDF_PATH='C:\Espressif\esp-idf-v5.5.5-clean'
& "$env:IDF_PATH\export.ps1"
idf.py -C firmware/esp32s3_controller fullclean build
```

Expected: all native tests pass, RP2040 remains byte-contract compatible, and ESP-IDF builds with the new timestamped APIs and no unused scheduler branch.

- [ ] **Step 5: Commit mouse scheduling and integration**

```powershell
git add firmware/esp32s3_controller/main/apex_runtime.hpp firmware/esp32s3_controller/main/apex_runtime.cpp firmware/common/tests/test_apex_runtime.cpp firmware/esp32s3_controller/main/main.cpp
git commit -m "fix(apex): merge jitter and schedule armor safely"
```

### Task 4: Verify client parity, lifecycle safety, and production hardware

**Files:**
- Modify: `src/apex_state.rs`
- Modify: `src/main.rs`
- Modify: `tests/test_apex_state_contract.rs`
- Modify: `android/app/src/test/java/com/periphmanager/android/transport/Pm1BleContractTest.kt`
- Create: `docs/superpowers/reports/2026-08-10-apex-action-engine-verification.md`

**Interfaces:**
- Add `ApexSettings::apply_neutral_parameter(&mut self, key: &str, value: &str) -> bool` and use it from desktop event/snapshot handling instead of maintaining a second mapping inside `main.rs`.
- Android remains controller-driven: `DeviceSnapshot.params` receives all seventeen fields from `Pm1Client.hotParams()` and `DashboardView` renders those exact values.
- No Android-local Apex defaults become authoritative.

- [ ] **Step 1: Write failing desktop and Android parity tests**

Name the breaks: dropping any `c1.f12..f20` value while parsing/refreshing, mapping a bind to the wrong desktop field, or replacing a controller value with a client default must fail.

Rust fixture:

```rust
#[test]
fn complete_neutral_snapshot_populates_every_apex_bind() {
    let mut settings = ApexSettings::default();
    assert!(settings.apply_neutral_parameter("c1.f12", "Mouse 6"));
    assert!(settings.apply_neutral_parameter("c1.f20", "Wheel Down"));
    assert_eq!(settings.x1_bind, "Mouse 6");
    assert_eq!(settings.wheel_up_bind, "Wheel Down");
    assert!(!settings.apply_neutral_parameter("c0.f12", "ignored"));
}
```

Android memory-transport fixture must return a complete literal map for `c1.f06..c1.f22`, attach a real `DeviceRepository`, await its synchronized snapshot, and assert `c1.f12 == "Mouse 4"`, `c1.f14 == "Caps Lock"`, and `c1.f20 == "Wheel Up"`.

- [ ] **Step 2: Run client tests and verify RED**

Run:

```powershell
cargo test --test test_apex_state_contract -- --nocapture
Set-Location android
.\gradlew.bat testDebugUnitTest --tests "com.periphmanager.android.transport.Pm1BleContractTest"
Set-Location ..
```

Expected: Rust fails because parameter application still lives privately in `main.rs`; Android fails until its memory controller can serve and preserve the full Apex snapshot fixture.

- [ ] **Step 3: Centralize desktop application and keep Android controller-owned**

Move the field-to-`ApexSettings` mutation from `TelebotDashboard::apply_controller_parameter()` into `ApexSettings::apply_neutral_parameter()`. `main.rs` calls that method and updates UI state only when it returns true. The method validates booleans, the 1..1000 ms idle range, supported resolution values, and all nine bind strings without inventing missing values.

Extend only the Android test rig so it can accept an explicit initial parameter map. Do not add Android-local Apex defaults. Verify that repository refresh and subsequent parameter events preserve the controller-provided values.

- [ ] **Step 4: Run the full verification matrix, flash COM11, and inspect the live contract**

Run:

```powershell
cmake --build firmware/common/build
ctest --test-dir firmware/common/build --output-on-failure
cargo test --all-targets -- --nocapture
Set-Location android
.\gradlew.bat testDebugUnitTest lintDebug assembleDebug
Set-Location ..
$env:IDF_PATH='C:\Espressif\esp-idf-v5.5.5-clean'
& "$env:IDF_PATH\export.ps1"
idf.py -C firmware/esp32s3_controller build flash -p COM11
git diff --check
```

After reboot, query `T`, `L`, and `H` on COM11. The live acceptance requires:

- `game=APEX` while testing the Apex page;
- `PM1 PARAMS 17` followed by every `c1.f06..c1.f22` exactly once;
- `mouse_q_drop=0`, `keyboard_q_drop=0`, and dedicated HID link ready;
- Android refresh over BLE shows all nine binding labels;
- Corsair Sabre Pro physical motion/buttons and Bloody Naraka Bladepoint Edition typing remain uninterrupted;
- jitter is visible with its master/toggle and both-button gate;
- X1, X2, wheel superglide, Shift+E quick rope, and armor sequences finish with no stuck key/button;
- moving the physical mouse during armor cancels it immediately;
- repeated context switches release every generated state.

Record exact build outputs, firmware hashes, COM11 snapshots, manual action results, and any remaining limitation in the verification report. Do not claim the hardware action itself passed until the user performs the physical trigger and confirms the observed result.

- [ ] **Step 5: Remove superseded code and commit verified client/runtime parity**

Delete unused Apex APIs, stale phase fields, unused vectors, and duplicate desktop mapping discovered by `rg`. Re-run the focused tests after deletion, then commit:

```powershell
git add src/apex_state.rs src/main.rs tests/test_apex_state_contract.rs android/app/src/test/java/com/periphmanager/android/transport/Pm1BleContractTest.kt docs/superpowers/reports/2026-08-10-apex-action-engine-verification.md
git commit -m "fix(apex): verify controller actions across clients"
```

## Plan self-review

- Spec coverage: the catalog task covers complete effective defaults; keyboard scheduler covers repeated E, movement, superglide, quick rope, arbitration, and neutral release; mouse task covers jitter, armor, resolution, elapsed-time gate, cancellation, and the 1000 Hz invariant; final task covers Android, desktop, lifecycle, builds, flash, and production hardware.
- Placeholder scan: every production change has a named API, a concrete behavior, and a focused test command; no implementation step is deferred or left unspecified.
- Type consistency: `apex_parameter_definition_t` is shared by runtime/protocol; timestamped keyboard and mouse APIs use `int64_t now_us`; scheduled armor output uses `ApexMouseOutput`; client fields remain `c1.f06..c1.f22`.
- Test honesty: native tests execute the real runtime with literal expected reports/timestamps; client tests use real parsers/repositories and mock only the in-memory transport boundary; hardware claims require physical confirmation.
