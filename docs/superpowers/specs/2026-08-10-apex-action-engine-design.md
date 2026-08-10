# Apex action engine correction design

## Status

Approved on 2026-08-10. This specification corrects the existing Apex runtime;
it does not replace the already implemented numeric context, controller-owned
storage, BLE/USB transports, physical bind capture, or G502-compatible RP2040
interfaces.

## Observed defects

The connected controller on COM11 reports only three stored Apex fields:

```text
c1.f07 1
c1.f14 Caps Lock
c1.f22 2560x1440
```

The firmware has internal defaults for the other fields, but `L` returns only
files that physically exist. Android therefore renders missing bindings as
`Unbound` and missing feature flags as disabled even though the ESP runtime may
be using different defaults.

The current action runtime also differs materially from the approved reference
at `C:\Users\gagar\Downloads\67\6767`:

- jitter emits an additional +/-1 mouse report for every physical report,
  potentially producing 2000 reports per second into a 1000 Hz RP2040 output;
- the X2 movement sequence runs once instead of repeating while held;
- quick rope starts on the wrong edge and emits the wrong sequence;
- armor change emits only `E` instead of its mouse/click/Tab sequence;
- executable tests cover only one generated keyboard sequence and do not
  validate the other actions, arbitration, cancellation, or output rate.

## Goals

- Keep ESP32-S3 as the sole authority for Apex settings, bindings, action
  state, scheduling, and effective defaults.
- Port the observable action behavior from the reference without Windows
  hooks, Raw Input, local phone/PC authority, blocking sleeps, or flash access
  on the HID path.
- Preserve physical mouse and keyboard passthrough as the highest-priority
  work and never double the steady-state 1000 Hz mouse report stream.
- Make every effective `c1.f06..c1.f22` value visible identically on Android
  and desktop, including controller firmware defaults.
- Guarantee neutral generated keyboard state after cancellation, disconnect,
  context change, reset, and completion.

## Architecture

`apex_runtime.cpp` becomes a single fixed-size, deadline-driven Apex action
engine. It consumes physical input edges and reports, updates action state, and
produces at most one merged mouse output plus the next complete generated
keyboard layer. It never sleeps, allocates, writes storage, or calls a
transport API.

`main.cpp` retains responsibility for transport and HID layer merging:

1. forward/merge the physical keyboard state first;
2. feed physical edges and mouse reports to the Apex engine;
3. merge a due jitter delta into the same physical mouse report;
4. publish generated keyboard state only after physical state is safe;
5. cancel generated state on context exit or device loss.

The existing RP2040 remains a transport/output device. It is not made a second
macro authority and its USB descriptors, VID/PID, MI_00, MI_01, and keyboard
interfaces remain unchanged.

## Effective parameter contract

The controller owns these effective defaults:

| Field | Meaning | Default |
| --- | --- | --- |
| `c1.f06` | repeated E action | `1` |
| `c1.f07` | jitter master enable | `0` |
| `c1.f08` | armor change | `1` |
| `c1.f09` | movement sequence | `1` |
| `c1.f10` | superglide | `1` |
| `c1.f11` | quick rope | `1` |
| `c1.f12` | E-action physical bind | `Mouse 4` |
| `c1.f13` | movement-sequence physical bind | `Mouse 5` |
| `c1.f14` | jitter toggle bind | `Caps Lock` |
| `c1.f15` | armor mode bind | `Scroll Lock` |
| `c1.f16` | shift bind | `Left Shift` |
| `c1.f17` | interact bind | `E` |
| `c1.f18` | jump bind | `Space` |
| `c1.f19` | movement bind | `W` |
| `c1.f20` | superglide bind | `Wheel Up` |
| `c1.f21` | armor mouse-idle window | `20` ms |
| `c1.f22` | UI resolution | `1920x1080` |

The runtime and `L` response use the same default lookup. A stored value
overrides its default; a missing value is returned as the effective default
without forcing a flash write. A captured bind or edited setting is still
persisted through the existing coalesced hot-parameter path. Parameter events
continue to use neutral `c1.fXX` keys.

## Scheduler and arbitration

All actions use absolute microsecond deadlines and fixed-size state. There is
no blocking delay and no unbounded event queue.

Priority is:

1. physical keyboard and mouse passthrough;
2. cancellation/release-all safety edges;
3. armor sequence after it has passed its gates;
4. one-shot quick-rope and superglide actions;
5. held movement sequence;
6. held repeated E action;
7. jitter overlay, which is independent mouse motion.

A higher-priority keyboard action preempts a lower-priority generated action by
publishing a neutral generated layer before its first edge. Held lower-priority
actions may resume only if their physical trigger remains down after the
higher-priority action completes. Repeated triggers are coalesced; they do not
grow a queue.

Every generated keyboard state is a complete eight-byte boot report. Each
observable press/release edge remains active long enough to cross the ESP-to-RP
UART path and at least one host USB poll. Physical keys are merged in the
existing physical layer and are never released by clearing the generated
layer.

## Action behavior

### Jitter

The feature has a persisted master enable and a runtime toggle controlled by
the configured `c1.f14` press edge. While runtime jitter is active and both LMB
and RMB are physically held, the engine follows the reference's bounded 3..5
pixel outward/return pattern with 1..4 ms cadence and its initial bounded
downward compensation. Bounded deterministic cadence tables are acceptable in
place of host randomness.

Jitter never creates a second mouse report merely because a physical report
arrived. A due delta is merged into that physical report with saturating
arithmetic. Consequently 1000 physical reports produce no more than 1000
mouse reports. Releasing either button immediately stops the overlay and
clears accumulated motion.

### Repeated E action

Holding the configured `c1.f12` bind repeatedly generates complete `E`
press/release states with reliable USB dwell and a bounded 5..10 ms cadence.
Releasing the bind stops the action immediately and clears only the generated
keyboard layer.

### Movement sequence

While `c1.f13` is held, the engine repeatedly performs the reference sequence:
Space, Left Shift held, three to seven W taps, Left Shift released. Each edge is
deadline-driven and observable over USB. Releasing `c1.f13` cancels the current
cycle and publishes neutral generated state.

### Superglide

A positive wheel edge matching `c1.f20` triggers Space down, then C, then a
complete generated release. The nominal reference gap is 3 ms; the firmware
may raise an individual dwell to the minimum required for reliable 1 kHz USB
delivery, but may not reorder or omit an edge.

### Quick rope

A configured shift state plus the press edge of configured interact (`c1.f17`)
triggers three to six Space taps with bounded 3..6 ms cadence. It triggers once
per interact press, not on interact release, and never repeats from held-key
reports.

### Armor change

The approved hardware-only algorithm is:

1. Pressing the configured `c1.f15` bind toggles armor mode.
2. The player opens the inventory; the game is responsible for placing the
   cursor at its expected center position.
3. On release of configured interact (`c1.f17`), the controller verifies that
   armor mode and `c1.f08` are enabled and that no physical mouse movement
   occurred for the real elapsed `c1.f21` milliseconds.
4. After the reference 10 ms start delay, the engine performs the four relative
   moves and clicks without blocking:
   - `(-580, +14)`, click;
   - `(0, +58)`, click;
   - `(0, +108)`, click;
   - `(0, +102)`, click;
   - press/release Tab.
5. Movement and click gaps follow the reference 13..16 ms bounded cadence.
6. For `2560x1440`, mouse deltas are scaled by `2560 / 1920`; for
   `1920x1080`, they are unchanged.
7. Any non-zero physical mouse movement after the sequence is armed cancels it
   immediately, clears pending generated clicks/keys, and leaves physical
   input untouched.

ESP32 cannot inspect the Windows cursor or foreground game without the hooks
that are explicitly excluded. It therefore relies on the game-provided center
position and the physical inactivity gate.

## Error and lifecycle behavior

- Leaving Apex, disconnecting either input device, resetting the bridge, or
  losing the ESP-to-RP link cancels all actions and publishes neutral generated
  keyboard state.
- Physical mouse movement cancels armor only; it does not cancel ordinary
  passthrough or an explicitly enabled jitter action.
- Saturation is applied when generated and physical mouse deltas are merged.
- Invalid parameters leave the previous effective value unchanged.
- Runtime telemetry changes only on meaningful state edges, never at the 1000
  Hz coordinate-report rate.

## Verification

Native executable tests must validate every complete action timeline, not
source strings or unused JSON vectors. Required cases include:

- all seventeen effective Apex fields are returned when storage is empty;
- stored fields override only their matching defaults;
- Android and desktop render those effective bindings and flags;
- jitter enable/toggle, both-button gate, amplitude/cadence, release stop, and
  one-output-per-physical-report invariant;
- held E repetition and immediate release cancellation;
- held movement-cycle repetition and preemption;
- superglide ordering and final neutral state;
- quick-rope press-edge-only trigger and tap count;
- armor idle gate based on elapsed time, both resolutions, exact four moves,
  clicks, Tab, and cancellation by physical movement;
- context switch, disconnect, reset, and preemption always release generated
  state;
- physical keyboard state survives generated-layer cancellation;
- no physical mouse/keyboard queue drops or stuck keys during a one-hour
  1000 Hz soak with concurrent Android/desktop hot-setting changes.

Hardware acceptance uses the production Corsair Sabre Pro mouse and Bloody
Naraka Bladepoint Edition keyboard through the powered hub, ESP32-S3 on COM11,
and the G502-styled RP2040 connected to Windows. Android is checked over the
already paired BLE transport. The implementation is not complete until native,
Rust, Android, RP2040, ESP-IDF, and hardware checks all pass.
