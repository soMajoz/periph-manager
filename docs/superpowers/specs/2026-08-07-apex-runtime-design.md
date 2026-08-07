# Apex runtime isolation and event-driven HID design

## Status

Approved design direction for implementation. The feature is split from the
existing Rust PMFW path and is intended to be implemented in a later plan.

## Goals

- Make Apex a separate controller context instead of a copy of the Rust page.
- Keep ESP32-S3 as the only authority for Apex settings, action phases, input
  edges, and `RUNNING/PAUSED` state.
- Port the observable behavior of `C:\Users\gagar\Downloads\67\6767` to a
  deterministic ESP32 state machine:
  - the X1 action is the source's repeated `E` action;
  - the X2 action is the source's `Space + LShift + W` sequence;
  - wheel-up triggers the source's SG sequence (`Space`, `C`, release `Space`);
  - `Shift+E` triggers the source's quick-rope jump sequence;
  - CapsLock toggles the jitter mode;
  - ScrollLock arms the armor sequence, which runs on `E` release only when the
    mouse has been stationary and the configured resolution is supported.
- Send only input edges from the host to the controller. Repeated keyboard
  reports are handled by the controller's local timers, not by PM1 traffic.
- Add a dedicated RP2040 keyboard output path without changing the existing
  mouse or PM1 interface contracts.
- Keep Rust PMFW profile data and Rust module controls unavailable in the Apex
  context.
- Improve Rust profile switching and persistence so physical mouse input is
  never blocked by archive writes, restores, or UI synchronization.
- Keep Rust's Kinematic Tremor isolated to the Rust runtime. Apex never calls
  the tremor function or receives tremor settings.

## Non-goals and safety boundaries

- Do not copy the host-side random worker or OS-specific cursor inspection from
  `6767` into firmware. Random values are replaced with bounded deterministic
  sequences and the controller uses input edges plus inactivity windows.
- Do not change VID/PID, the generated serial format, the `4B` suffix, MI_00,
  or the MI_01 PM1 usage/report sizes.
- Do not implement a Telegram disguise, anti-cheat evasion, memory obfuscation,
  or randomized wire protocol. The wire format is made game-agnostic for
  maintainability and privacy, not as a security boundary.
- Do not persist desktop live state or console logs in local files.

## Context separation

The desktop owns two in-memory contexts:

```text
RustContext {
    PMFW package,
    selected profile,
    Rust controls and per-profile modules,
    Rust runtime mirror,
}

ApexContext {
    ApexSettings,
    Apex binding catalog,
    Apex runtime mirror,
}
```

`ApexContext` has no `ProfileEngine`, weapon map, Rust sensitivity fields, or
Rust module fields. Selecting `APEX` clears the active Rust view and loads only
the Apex state confirmed by ESP32. Selecting `RUST` performs the inverse
operation without copying values between contexts.

The ESP32 archive format becomes version 2 and carries a required game-context
tag. A Rust archive retains the current `control_state`, profile metadata,
packs, and presets. An Apex archive contains only `apex_settings`, neutral
binding IDs, and Apex feature state. A version-1 archive without a context tag
is migrated as Rust. A first-time Apex context starts from validated defaults.
The selected game still uses the existing transactional, game-scoped A/B
LittleFS paths; switching games never rewrites the other game's archive.

## Apex settings and runtime

`ApexSettings` is a separate Rust/ESP32 data model. It contains:

- supported resolution (`1920x1080` or `2560x1440`);
- one enable flag per action (E action, Space/LShift/W action, jitter, armor,
  SG, quick rope);
- neutral bind IDs for X1, X2, CapsLock, ScrollLock, Shift, E, Space, W, and
  wheel-up;
- the inactivity threshold for armor and bounded cadence values for local
  action sequences;
- the requested MantleBoost UI mode, represented as a validated enum rather
  than a free-form string.

The runtime is implemented in `apex_runtime.cpp/.hpp`, not in
`profile_runtime.cpp`. It consumes physical mouse reports and keyboard edge
events, keeps a bounded state machine per action, and exposes:

```cpp
void apex_runtime_on_mouse_report(uint8_t buttons, int32_t dx, int32_t dy,
                                  int8_t wheel);
void apex_runtime_on_keyboard_binding(const char *bind, bool pressed);
bool apex_runtime_take_mouse_delta(int16_t *x, int16_t *y);
bool apex_runtime_take_keyboard_report(uint8_t report[8]);
bool apex_runtime_take_runtime_change(ApexRuntimeSnapshot *snapshot);
```

Every trigger is edge-based. Release paths always cancel the active action and
enqueue a zeroed keyboard report. The local timers are deterministic and
bounded; no unbounded loop or entropy source is allowed in a HID callback.
Armor has three explicit gates: the feature is enabled, the configured
resolution is supported, and no non-zero physical mouse delta was received in
the inactivity window before `E` is released. The routine is never started by
an `E` press or by a repeated keyboard event.

Jitter is an opt-in Apex action implemented as a bounded, low-frequency,
deterministic movement overlay while its configured button conditions are true.
It is not the Rust Kinematic Tremor implementation.

## Wire protocol and queues

The PM1 wire protocol does not contain game names. It uses a numeric context
and field schema:

```text
SET CTX 0|1
S c1.f07 1
S c1.b03 Mouse 4
PM1 EVENT ... ctx=1 type=runtime ...
```

`ctx=0` and `ctx=1` are stable protocol identifiers. The desktop/firmware
schema table maps them to Rust/Apex internally; that mapping is not serialized
on PM1. `PARAM_OK`, error events, ACKs, snapshots, and parameter events carry
only context and numeric field IDs. Values containing spaces remain Base64
encoded. Unknown context or field IDs are rejected without changing state.

The host sends `K` only when a tracked key changes from pressed to released or
released to pressed. The ESP32 deduplicates the edge and performs any repeated
action locally. Existing legacy commands remain available for compatibility.

The RP2040 keeps its existing packet families and adds a separate keyboard
output packet family with its own CRC, sequence, queue, and reset handling.
The response scheduler priority is:

```text
PM1 replies/events > physical mouse reports > keyboard/gamepad reports
```

Optional output may be dropped under pressure, but PM1 data and mouse reports
must not be corrupted. HID unmount, link reset, and controller disconnect
flush every optional queue and emit all-zero keyboard state.

## Desktop UI and synchronization

The game dropdown remains in the first navigation tile. On Apex it renders only
the Apex action cards, bind controls, resolution/UI mode, and a live state card;
Rust profile library and Rust module cards are not mounted.

Each edit is transactional:

```text
S c1.<field> <value>
<- PM1 PARAM_OK
<- parameter event
<- Apex runtime snapshot/change
```

The UI changes its confirmed value only after the matching controller event.
Rapid changes coalesce to the latest value. A rejected update leaves the last
confirmed value visible and logs the error in the in-memory console.

Pause/running is never toggled locally. A physical bind is processed on ESP32,
which emits the resulting state; the desktop mirrors that event. No periodic
`T` query is used in the normal path. A single `T`/snapshot request is reserved
for a detected event gap, boot change, or legacy firmware fallback.

## Persistence and restore optimization

Hot parameters and full archives have separate paths:

- a profile selection or Apex field edit updates the in-memory controller
  snapshot and sends one hot parameter;
- the ESP32 schedules NVS/LittleFS persistence on a low-priority worker after a
  short debounce, coalescing repeated writes by key;
- a full archive is generated only for structural changes (profile order,
  profile names, packs, presets, or a deliberate archive save);
- archive writes target the inactive A/B slot, validate CRC and schema, then
  atomically flip the active slot;
- restore is streamed in chunks by the transport worker. The mouse task keeps
  consuming physical reports while a prepared profile/config snapshot is
  validated. The final swap is a short atomic pointer/index update;
- no flash commit, archive serialization, or PM1 response wait is performed in
  the physical mouse/HID callback.

The desktop `DeviceSyncController` tracks independent revisions for hot state
and archives. A newer revision cancels or supersedes an in-flight full archive;
intermediate profile clicks are not serialized. This removes the current
profile-switch freeze and prevents a stale restore from rolling back the
visible pause/profile state.

## Rust Kinematic Tremor correction

Kinematic Tremor remains a Rust-only option. The baseline Rust PMFW trajectory
must be byte-for-byte equivalent in shot endpoints and timing when tremor is
off. When enabled, the host preview and ESP32 use the same bounded velocity/
acceleration envelope with zero perturbation at segment boundaries. Fixed
amplitude noise and abrupt sign flips are not allowed. Apex never receives the
tremor flag or calls this code.

Telemetry records last calculation time, maximum time, late ticks, and total
ticks in memory. It is exposed for diagnostics without influencing movement.

## Error handling and verification

Required tests cover:

- neutral context/field frame parsing and rejection of game-specific wire
  strings;
- Apex trigger press/release edges, action cancellation, resolution gates,
  deterministic cadence, and release-all behavior;
- Rust/Apex context isolation and version-1 archive migration;
- coalesced hot writes, archive identity checks, non-blocking restore, and stale
  snapshot rejection;
- runtime event authority for physical pause/running changes;
- RP2040 packet CRC, queue priority, reset/unmount, and no PM1 starvation;
- Rust tremor-off equivalence, tremor-on continuity, and ESP32 calculation
  budget;
- desktop UI not mounting Rust controls under `ctx=1`;
- existing hidden HID No-Touch tests and full host/firmware builds.

Acceptance commands:

```text
cargo test --all-targets -- --nocapture
cmake --build firmware/rp2040_mouse_bridge/build
idf.py build
```

The deferred hardening idea (separate release builds with symbol/path stripping
and reproducibility) may be reviewed independently. Telegram disguise and
anti-analysis behavior are explicitly outside this feature.
