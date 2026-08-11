# Permanent XInput composite and controller binding design

## Status

Approved on 2026-08-11. Implementation has not started.

This specification supersedes the generic `MI_03` gamepad portions of
`2026-08-07-composite-input-game-context-design.md`. The existing mouse,
keyboard, hidden PM1, controller-owned state, Rust/Apex context, BLE owner,
and Apex action-engine contracts remain in force.

## Purpose

Expose a complete Xbox 360-compatible controller from the RP2040 while the
existing G502-compatible mouse, boot keyboard, and hidden PM1 control channel
remain enumerated and usable. The USB configuration is permanent: choosing
Mouse or Joystick changes routing on the ESP32-S3 but never disconnects or
re-enumerates the RP2040.

Let the user assign physical keyboard and mouse inputs to every gamepad
control from the desktop and Android applications. Physical input capture is
performed by the ESP32-S3. The applications use no keyboard hooks, Raw Input,
accessibility capture, or locally authoritative mapping store.

## Goals

- Make Windows see a real XInput-compatible Xbox 360 controller, not only a
  generic DirectInput HID gamepad.
- Keep mouse, keyboard, XInput, and PM1 functions present at the same time.
- Translate physical keyboard and mouse state into a complete canonical
  gamepad state on the ESP32-S3.
- Keep physical mouse and keyboard processing above settings, storage, BLE,
  console, and other background work.
- Apply mapping and tuning changes immediately after controller confirmation.
- Store mappings, presets, and active input mode only on the ESP32-S3.
- Provide the same binding model and recognizable Xbox 360 artwork on desktop
  and Android without expanding the current application window.
- Preserve the meaning of Apex jitter while making its Joystick-mode output a
  physically possible right-stick trajectory.

## Non-goals

- Do not install a Windows virtual-gamepad driver, input filter, hook, or
  interception service.
- Do not make the PC or phone translate live physical input.
- Do not switch USB descriptors when the active game or input mode changes.
- Do not copy PadForge application code or its CC BY-NC-SA licensed UI.
- Do not add an unbounded UART, USB, BLE, capture, or persistence queue.
- Do not claim Xbox console compatibility. The first acceptance target is the
  standard Windows XInput stack.

## Selected references

- GP2040-CE provides the MIT-licensed Xbox 360 XInput report and TinyUSB
  vendor-driver reference. The audited reference is upstream commit
  `d2056cddbf9ea758dfa6dd4687f9855c8f59f74f`.
- Gamepad Asset Pack provides the selected layered Xbox 360 SVG/PNG artwork.
  The audited reference is upstream commit
  `a6d1113b0b3b2438bbbcb08a33f9a25eb2391d7c` and is licensed under MIT by
  Al. Lopez. Only the required Xbox 360 assets are vendored, together with the
  full license and attribution.
- PadForge is a UX reference for a large controller preview, per-control
  selection, annotations, and sequential `Map All`. No PadForge code or
  CC BY-NC-SA application asset is copied.

The Gamepad Asset Pack author warns that some platform imagery may be
unsuitable for a commercially certified product. Before commercial
distribution, replace the visual layer with a platform-authorized pack or the
CC0 `XboxControllerAllButtons.svg` Wikimedia asset. This does not affect the
binding geometry, protocol, or firmware.

## Permanent USB topology

The RP2040 presents one composite USB device and one configuration containing
four logical functions:

1. the existing G502-compatible HID mouse;
2. the existing hidden PM1 HID function;
3. the existing boot keyboard;
4. an Xbox 360 XInput function.

The XInput function is not described as a generic HID gamepad. It uses a
custom TinyUSB application driver and the working Xbox 360 vendor interface
family (`0xFF/0x5D`) derived from GP2040-CE. Its canonical input payload is the
packed 20-byte Xbox 360 report:

```text
report_id, report_size,
buttons1, buttons2,
left_trigger, right_trigger,
left_x, left_y, right_x, right_y,
reserved[6]
```

The composite descriptor may require more than one USB interface for the
single logical XInput function. Any companion audio/plugin/security
interfaces required by the Windows driver remain part of that function and
are inert unless the driver requires a response. Interface and endpoint
numbers are allocated once and then protected by descriptor contract tests.

Windows binding uses the standard in-box XUSB driver through the compatible
ID expected by the installed `xusb22.inf`. The implementation must prove that
the XInput function binds without changing the established device identity
used by the G502-compatible mouse and without requiring a third-party driver.
The descriptor-only prototype is a hard gate before the translation engine is
integrated.

All logical functions remain mounted in both input modes. There is no USB
detach, descriptor switch, VID/PID switch, or application reconnect when the
mode changes.

## Input-mode behavior

### Mouse mode

- Physical mouse reports continue to the G502-compatible mouse function.
- Physical keyboard reports continue to the boot-keyboard function.
- The XInput function remains present and reports one neutral state, followed
  by neutral keepalive behavior only when required by the driver.
- PM1 remains active.

### Joystick mode

- Before routing changes, the ESP32-S3 publishes a neutral mouse-button state,
  neutral keyboard state, and neutral XInput state.
- Physical keyboard and mouse input then update only the canonical gamepad
  state according to the active mapping.
- The mouse and keyboard USB functions remain mounted but neutral.
- PM1 remains active.

A confirmed mode transition is atomic from the clients' perspective. If the
transition fails, the old mode and old routing remain authoritative.

## ESP32-S3 gamepad authority

The ESP32-S3 owns:

```text
input_mode
gamepad_mapping
gamepad_tuning
active_mapping_preset
physical_keyboard_state
physical_mouse_state
canonical_gamepad_state
apex_generated_gamepad_layer
```

The RP2040 owns no mapping and runs no Apex actions. It validates transport
frames, retains the newest complete canonical state, and serializes it into
the XInput report.

Physical input callbacks update fixed-size RAM state only. They do not write
flash, wait for BLE/PM1, allocate an archive, or call a blocking persistence
path. Persistence is coalesced in the existing background state pipeline.

The canonical state contains every Xbox 360 control:

- A, B, X, Y;
- LB, RB, LT, RT;
- Back, Start, Guide;
- D-pad up/down/left/right;
- left- and right-stick clicks;
- signed 16-bit left- and right-stick X/Y axes.

Digital sources drive buttons and full-scale trigger values. Opposite digital
stick directions use the existing selected SOCD rule, with neutral as the safe
default. Axis composition and generated overlays use saturating arithmetic
and radial clamping.

## Mapping model

Mappings are controller-owned, versioned, validated, and included in the
transactional controller archive. A mapping target may have multiple sources,
and one source may drive multiple targets. Duplicate mappings are legal and
are shown as warnings rather than rejected.

Supported physical sources are:

- keyboard HID usage plus modifier side;
- mouse buttons, including the supported extended buttons;
- wheel up/down/left/right edges;
- mouse X/Y motion as a dedicated continuous source pair.

The first release does not encode human-readable game or action words in the
wire protocol. Source and target IDs, operations, replies, and events are
opaque tokens defined in one shared internal correspondence table. UI labels
exist only in desktop/Android presentation code.

The approved default mapping is:

| Physical input | Xbox 360 target |
| --- | --- |
| W / A / S / D | Left stick up / left / down / right |
| Mouse X / Y | Right stick X / Y |
| LMB / RMB | RT / LT |
| Space / Left Ctrl | A / B |
| E / R | X / Y |
| Q / Mouse 4 | LB / RB |
| Left Shift / MMB | Left-stick click / right-stick click |
| Arrow keys | D-pad directions |
| Tab / Escape | Back / Start |
| Unbound | Guide |

The default is materialized by the ESP32-S3 when no valid mapping archive is
present. Clients display the effective controller state; they do not synthesize
their own fallback mapping.

Mouse-to-stick tuning is stored beside the mapping and includes sensitivity,
deadzone, response curve, inversion flags, and a radial maximum. Invalid or
non-finite values leave the previous effective tuning unchanged.

## ESP32-S3 to RP2040 transport

The existing dedicated 1 Mbps UART2 link remains the physical-input path:

```text
ESP GPIO16 TX -> RP GP5 RX
ESP GPIO15 RX <- RP GP4 TX
ESP GPIO14 RTS -> RP GP6 CTS
ESP GPIO13 CTS <- RP GP7 RTS
GND <-> GND
```

The existing GPIO17/GPIO18 to GP0/GP1 link remains separate and is not
repurposed by this feature.

Joystick mode adds a fixed-size, versioned frame containing a sequence number,
the complete canonical gamepad state, and an integrity check. Partial deltas
are not allowed across this boundary. A corrupted or out-of-order frame is
discarded; it never partially mutates the RP2040 state.

The physical-input scheduler prioritizes, in order:

1. physical mouse/keyboard state and safety-neutral edges;
2. the newest complete gamepad state;
3. capture notifications;
4. confirmed hot-setting events;
5. console and telemetry.

Flow control is enabled on the dedicated link. A superseded unsent gamepad
state is replaced by the newest complete state rather than growing a queue.
Button release edges and explicit neutral states are never dropped. If the
UART becomes stale or the ESP resets, the RP2040 publishes a neutral XInput
state and releases keyboard/mouse buttons.

## Apex and jitter behavior

Mouse mode retains the approved Apex action-engine behavior.

In Joystick mode, physical mouse movement first produces the right-stick
vector. While jitter is enabled and its existing LMB+RMB gate is satisfied,
the Apex layer adds a bounded cyclic right-stick vector:

```text
right_stick = radial_clamp(physical_mouse_vector + jitter_vector)
```

Each generated phase lasts at least one USB frame. The cycle always returns
toward the physical vector, never requires an impossible discontinuity, and
ends at the current physical vector when the gate is released. Physical input
has priority and remains present in the combined result. Cancellation,
context exit, disconnect, reset, or stale UART publishes the required neutral
generated layer.

Other Apex keyboard sequences use their mapped gamepad targets in Joystick
mode. They remain deadline-driven and fixed-size; no sleep or blocking USB
operation is introduced.

## Controller binding UI

Desktop and Android use the selected layered Xbox 360 artwork and one canonical
normalized geometry manifest. The manifest defines visual layers, hit regions,
target IDs, focus order, and stick sub-controls. Platform-specific rendering
may differ, but contract tests must prove the same target set and normalized
regions.

The binder is a full-viewport modal inside the existing application surface.
It does not resize the desktop window, create horizontal overflow, or make the
outer page scroll.

Default presentation is a clean, centered controller with no permanent
leader-line spiderweb. Selecting a visible control:

1. highlights the exact controller layer;
2. opens a compact binding panel;
3. shows all confirmed physical sources for that target;
4. offers add, remove, clear, reset-default, and cancel actions;
5. starts physical capture only after an explicit add/replace action.

Selecting a stick exposes its four digital directions and stick click. The
right stick also shows the dedicated `Mouse X/Y` continuous source. On Android
the compact panel is a bottom sheet; on desktop it uses otherwise empty modal
space without changing the window dimensions.

`Assign all` walks the targets in a deterministic order. The user may skip,
clear, go back, cancel, or finish. Every step uses the same ESP32 capture path
as a one-off assignment.

## Capture and confirmation flow

The application requests capture for one opaque target ID. The ESP32-S3 then
observes the next eligible physical keyboard or mouse edge and returns an
opaque physical-source ID. Ordinary offline scripts and passthrough continue;
capture is observation, not ownership of the physical input.

The application presents the candidate and sends the mapping mutation. It
does not show the change as final until the ESP32-S3 confirms the authoritative
mapping event. Confirmation is broadcast to all subscribed control routes so
desktop and Android converge if both are connected.

Capture events are higher priority than telemetry on UART, USB PM1, and BLE.
Only one capture session exists at a time. A competing client receives the
opaque busy response. Capture has a bounded timeout and is cancelled on route
disconnect, mode reset, owner reset, or explicit cancel.

No client stores controller mappings as an authority. Local state may retain
only UI focus, scroll position, and the bonded device identity. Reconnect
requests a fresh controller snapshot before mapping controls are enabled.

## Persistence and hot application

Mapping mutations validate in RAM, atomically replace the effective mapping,
emit confirmation, and schedule a coalesced background save. The physical
path begins using the confirmed RAM mapping immediately; it never waits for
flash.

The transactional archive includes schema version, mapping version, mapping
entries, tuning, and active preset. Import validates the entire replacement
before activation. Power loss during save restores either the previous valid
archive or the complete new archive, never a partial mapping.

Full archive import/restore and profile-firmware transfer keep their existing
exclusive route ownership. Ordinary mapping changes are rejected as busy
during a destructive restore rather than applied to state that is about to be
replaced.

## Failure handling

- A capture timeout or disconnect leaves the previous confirmed mapping
  unchanged and returns the UI to the selected target.
- A rejected mapping mutation leaves the previous confirmed mapping visible.
- Event sequence gaps use journal replay or a fresh snapshot; clients do not
  guess whether a bind succeeded.
- BLE or direct-UART loss never affects offline mapping execution.
- USB XInput OUT traffic such as LED or rumble commands is consumed by a
  bounded RP2040 handler and can never block IN reports. Rumble is optional in
  the first release and may be acknowledged then ignored.
- XInput queue pressure replaces only an unsent older complete state. It never
  drops a safety neutral or mutates mouse/keyboard queues.
- Invalid descriptor binding, endpoint exhaustion, or failure to load the
  standard Windows XUSB driver blocks release of the feature; it is not hidden
  behind a generic-HID fallback presented as XInput.
- Leaving Joystick mode, losing either physical device, resetting either chip,
  or detecting stale inter-chip transport publishes neutral gamepad state and
  releases all emulated controls.

## Verification gates

### Descriptor and Windows gate

1. Build a descriptor-only RP2040 prototype before translation integration.
2. Dump and freeze the complete descriptor tree, interface grouping, endpoint
   uniqueness, report sizes, and Microsoft compatible-ID response.
3. Verify on Windows 11 that Device Manager and an XInput test application see
   one Xbox 360 controller while the existing G502 mouse, boot keyboard, and
   PM1 interface remain present.
4. Verify that Mouse/Joystick and Rust/Apex switches cause no USB disconnect,
   reconnect sound, device-instance change, or PM1 loss.
5. Verify that no third-party Windows driver or filter is installed.

### Native and firmware tests

- Exact packed XInput report layout, button masks, signed axis endian order,
  trigger range, neutral report, and radial clamp.
- Default mapping, many-to-many mapping, duplicate warning metadata, source
  validation, SOCD, and controller-authoritative fallback behavior.
- Full-state UART framing, CRC/integrity rejection, sequence wrap, stale-link
  neutral, flow-control pressure, newest-state replacement, and release-edge
  preservation.
- Atomic Mouse/Joystick transition and release-all behavior.
- Joystick jitter cycle, physical-vector priority, phase dwell, radial bound,
  gate release, cancellation, and final physical/neutral state.
- Capture arbitration, timeout, cancellation, competing routes, confirmation
  broadcast, event replay, and snapshot recovery.
- Transactional save/import, migration from archives without mapping data,
  power-loss recovery, and controller-only authority.

### Desktop and Android tests

- The geometry manifest contains exactly the same target IDs on both clients.
- Every visible control has a non-overlapping usable hit region at supported
  desktop and phone sizes; screenshot tests cover the smallest viewport.
- Controller selection, stick sub-controls, add/remove/clear/reset, duplicate
  warnings, sequential assignment, cancel, retry, and confirmed-state styling.
- Captured keyboard and mouse sources come only from ESP32 events.
- A timeout, rejection, route loss, or event gap never displays an unconfirmed
  mapping as saved.
- USB serial and BLE drive the same repository/state behavior.

### Real-hardware acceptance

Use the production Corsair Sabre Pro mouse and Bloody Naraka Bladepoint
Edition keyboard through the powered hub, ESP32-S3 on COM11, and the RP2040
connected to Windows with its existing G502-compatible identity.

Required runs:

- boot and reconnect with all physical devices already attached;
- switch Mouse/Joystick and Rust/Apex repeatedly without re-enumeration;
- exercise every Xbox control in the Windows XInput tester;
- bind every supported keyboard key, mouse button, wheel direction, stick
  direction, trigger, and multi-target mapping from desktop and Android;
- reboot both chips and verify controller-owned restoration;
- disconnect a device while its mapped button is held and verify neutral;
- run Apex jitter with continuous physical aiming and verify bounded cyclic
  right-stick movement without losing physical movement;
- run one hour of 1000 Hz mouse input with concurrent keyboard input, BLE and
  desktop hot changes, capture, console traffic, and XInput OUT traffic;
- observe zero stuck controls, physical-input drops, ESP/RP resets, event gaps,
  USB reconnects, and unconfirmed UI state.

Implementation is complete only after the descriptor/Windows gate, automated
tests, both firmware builds, both client builds, and real-hardware acceptance
pass.
