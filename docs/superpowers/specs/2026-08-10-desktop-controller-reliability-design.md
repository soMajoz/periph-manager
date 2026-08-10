# Desktop controller reliability design

## Status

Approved on 2026-08-10. This specification brings the desktop controller
client to the recovery behavior already proven by the Android client. It does
not change controller ownership of profiles or settings and does not remove
Telegram functionality.

## Observed failure

The real hidden-bridge regression test reproduced this sequence:

```text
QS
PM1 EVENTS READY boot=62698 seq=790
T
PM1 RUNTIME game=APEX ...
RT 1
PM1 PARAM_OK ctx 1
QX 62698 791
RT 0
PM1 PARAM_OK ctx 0
Controller did not answer in time.
```

The controller accepted and persisted the requested context, but the desktop
client did not observe the following runtime/metadata event. The desktop
currently treats the missing event as failure of the entire switch. This
leaves the UI behind the controller, produces `Controller did not answer in
time`, and can make subsequent requests appear broken.

Android already handles the same condition differently: it treats the `RT`
reply as command acceptance, waits for an event, then requests the
authoritative runtime through `T` if the event was not observed. The desktop
must use the same controller-authoritative recovery principle.

## Goals

- Switch Rust/Apex reliably when an event is delayed, duplicated, or lost.
- Never show a locally predicted context as confirmed.
- Prevent visible `Apex -> Rust -> Apex -> Rust` oscillation after one user
  action.
- Coalesce repeated selections so only the newest user intent remains.
- Keep a confirmed context active if its subsequent settings refresh must be
  retried.
- Recover event subscription and request/response framing without requiring an
  application restart.
- Keep one owner of transport reads and command serialization.
- Preserve Telegram behavior and keep the auditor isolated from the main GUI.

## Non-goals and safety boundary

- No Windows keyboard hooks or Raw Input are added.
- No client becomes a settings source of truth.
- No executable, strings, or modules are disguised or encrypted to evade
  Vanguard, EAC, BattlEye, or another anti-cheat system.
- The executable name is not changed for deceptive process masquerading.
- Telegram code is not deleted or functionally reduced by this work.
- Firmware changes are not required merely to compensate for a fragile
  desktop client. A later firmware reliability improvement may repeat
  snapshots, but the client must remain correct when an event is lost.

## Selected architecture

### Controller-authoritative context selection

Desktop context selection becomes a state machine instead of one synchronous
`RT` plus a mandatory event wait:

1. Serialize the newest requested context through the existing bus owner.
2. Send opaque `RT <id>` and require its matching `PM1 PARAM_OK ctx <id>`.
3. Mark the request as accepted but not yet confirmed.
4. Observe subscribed events for the requested context for a bounded 1500 ms.
5. If no matching event arrives, issue `T` through the same command path.
6. Parse the returned runtime and confirm only if its game equals the requested
   context.
7. If the event stream reported a gap or boot change, resubscribe and request a
   fresh snapshot before accepting later asynchronous state.
8. Publish one confirmed result to the UI. Old queued context events are ACKed
   for transport progress but cannot overwrite the newer confirmed selection.

An `RT` acknowledgement alone never changes authoritative UI state. A matching
event or `T` runtime response does. Conversely, a lost event after a successful
`RT` is recoverable and does not turn the whole session into a fatal error.

The 1500 ms event-confirmation budget matches Android. The existing PM1 request
timeout remains the upper bound for the fallback request. Recovery uses
observed protocol state, never a fixed sleep that assumes completion.

### Latest-intent coalescing

The desktop UI owns at most one in-flight context selection and one pending
latest target. Clicking another game while a switch is active replaces the
pending target; it does not create another worker or FIFO backlog.

When an operation finishes, the worker compares the confirmed context with the
latest target:

- if they match, it publishes the result and becomes idle;
- if they differ, it immediately performs one new selection for that latest
  target;
- intermediate targets that were replaced are never applied to the UI.

Each request has a monotonically increasing local generation. A worker result
whose generation is no longer current may update transport health but cannot
change the selected page or load game-scoped state.

### Refresh after confirmation

After the controller confirms the requested context, the desktop refreshes
that context's hot parameters using the existing `L` command. Rust profile
firmware/catalog work follows only for a confirmed Rust context.

Context confirmation and settings refresh are separate outcomes:

- a confirmed context is shown immediately;
- a successful refresh replaces the page state with controller values;
- a temporary refresh failure keeps the confirmed page selected, displays a
  non-blocking `settings refresh retrying` state, and schedules bounded
  recovery through the same bus owner;
- stale values from the previous context are never rendered under the new
  context;
- failure to refresh does not roll the controller back and does not disable
  unrelated controls or the console.

Only one automatic refresh retry is attempted immediately. If it fails, the
normal reconnect/resync control remains available and the error is reported
without looping indefinitely.

### Event handling and stream ownership

The existing long-lived reader remains the only transport reader. Context
selection, fallback `T`, resubscription, and `L` all consume lines through the
same `BusInterface` command serialization. No parallel command thread reads
the HID or COM stream directly.

Event processing continues to ACK every valid frame. A duplicate frame is
ACKed and ignored. A sequence gap or boot change clears unsafe queued state,
marks resynchronization required, and retains self-contained control events
such as tokenized bind captures according to the existing rules.

The context waiter must not return the raw receive timeout directly. On expiry
of the event-confirmation budget it deliberately enters authoritative `T`
recovery. Transport disconnect, malformed runtime, controller rejection, and
failure of both event confirmation and fallback runtime remain real errors.

## Desktop UI behavior

The old page stays visible while a new context is merely requested. A compact
pending state disables redundant selection of the same target but still lets
the user select the other target, which becomes the pending latest intent.

On confirmation, the UI changes exactly once to the final requested context.
It does not optimistically switch and does not replay stale context events.
Errors distinguish:

- command rejected;
- transport disconnected;
- controller state could not be confirmed;
- context confirmed but settings refresh needs recovery.

The last category is degraded state, not a failed context switch.

## Telegram and auditor boundaries

Telegram functionality remains available exactly as before. This reliability
work does not delete `bot_service`, alter its protocol, hide its strings, or
rename the executable for anti-cheat evasion.

The main dashboard type is renamed from `TelebotDashboard` to the neutral,
accurate `PeriphDashboard`; this is an internal readability change only.

`sys_auditor.rs` is already compiled only by the dedicated `pc_auditor` and
`audit_viewer` binaries. A build/source contract test will protect this
boundary by checking that the main GUI module tree does not include
`sys_auditor`. It will not obfuscate auditor strings or change how the separate
auditor binaries operate.

## Failure handling

- `RT` rejection leaves the prior confirmed context unchanged.
- Missing context event triggers `T` recovery after 1500 ms.
- A matching `T` response completes the switch even when no event arrived.
- A mismatching `T` response leaves the old UI context and reports that the
  controller did not apply the request.
- Event gap/boot change requires resubscription and a fresh authoritative
  snapshot before later queued events are trusted.
- A failed post-confirmation `L` refresh keeps the confirmed context, clears
  old-context settings from display, and performs one bounded retry.
- Disconnect cancels the active generation and pending target. Reconnect starts
  from a fresh controller snapshot rather than replaying an old UI request.
- Repeated clicks never create concurrent readers, multiple bus workers, or an
  unbounded queue.

## Verification

### Deterministic Rust tests

- `RT` ACK followed by a matching event confirms without `T`.
- `RT` ACK with no event performs `T` recovery and confirms a matching runtime.
- `RT` ACK followed by a mismatching runtime is rejected.
- Event gap during selection resubscribes and confirms only from a fresh
  snapshot/runtime.
- Duplicate and stale events cannot roll a confirmed context backward.
- Rapid `Rust -> Apex -> Rust` requests execute only the in-flight target and
  final latest target; an obsolete worker generation cannot update the UI.
- A failed `L` after confirmed context returns a degraded refresh result rather
  than failing the context selection.
- One refresh retry succeeds without switching the page twice; two failures do
  not loop.
- Input-mode selection uses the same confirmation/recovery primitive so it
  cannot retain the old timeout-only defect.
- The main GUI source does not include `sys_auditor`; Telegram remains included
  and its existing CLI tests continue to pass.
- The dashboard rename leaves no `TelebotDashboard` reference.

### Real controller

With the hidden bridge and, when available, COM11:

- alternate Rust/Apex at least 100 times;
- click the selector rapidly in both directions;
- switch while mouse traffic, keyboard typing, BLE Android control, console
  events, and hot-parameter edits are active;
- force an event resubscription and repeat switching;
- disconnect/reconnect the control transport during a pending switch;
- verify no UI oscillation, `Controller did not answer in time`, event-gap
  storm, dead bus, or application restart is required;
- verify Android and desktop converge on the same controller context and hot
  values;
- verify physical Corsair Sabre Pro and Bloody Naraka input remain unaffected.

## Acceptance criteria

- A lost post-`RT` context event is recovered through `T` and is not surfaced
  as a fatal timeout when the controller already applied the context.
- One user selection causes at most one visible context transition.
- Latest-intent coalescing prevents stale worker results from changing pages.
- A post-confirmation settings-refresh failure does not roll back the selected
  game or make the control application unusable.
- All transport reads remain owned by the single existing reader.
- Android and desktop display controller-confirmed state only.
- Telegram behavior remains present.
- `sys_auditor` remains absent from the main GUI module tree.
- No anti-cheat evasion, string obfuscation, or deceptive process naming is
  introduced.
