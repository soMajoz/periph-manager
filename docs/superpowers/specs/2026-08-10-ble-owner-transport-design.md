# BLE owner transport design

Date: 2026-08-10

## Purpose

Add an Android control transport over Bluetooth Low Energy (BLE) without
weakening the physical mouse and keyboard path. The ESP32-S3 remains the only
source of truth. Android and the PC are control clients that display and change
the state confirmed by the controller.

The design replaces the rejected Wi-Fi transport. Hardware testing showed that
the Wi-Fi runtime consumed internal memory needed by the ESP-IDF USB host. The
result was `ESP_ERR_NO_MEM` while allocating endpoint and control pipes, which
prevented the Bloody Naraka keyboard from enumerating. BLE must therefore be
isolated from the USB fast path and must yield to USB recovery.

## Scope

This design covers:

- a custom BLE GATT transport on the ESP32-S3;
- one bonded Android owner;
- physical pairing and owner recovery through the ESP32-S3 `BOOT` button;
- concurrent PC and Android control;
- transport framing, queue priorities, reconnect behavior, and long-transfer
  ownership;
- Android integration through the existing `Pm1Duplex` boundary;
- removal of the superseded Wi-Fi implementation;
- automated and real-hardware acceptance tests.

This design does not change:

- the ESP32-S3-to-RP2040 HID wiring or its priority;
- USB HID descriptors exposed by the RP2040;
- the rule that profiles, binds, presets, and runtime settings belong to the
  controller;
- the meaning of existing PM1 commands and events;
- normal offline execution of scripts when no control client is connected.

## Selected approach

Use a custom GATT service implemented with the ESP-IDF NimBLE host. Configure
NimBLE for one peripheral connection, one bonded owner, no central/scanner
role, and only the required service and characteristics.

The alternatives were rejected as follows:

- a UART-compatible public BLE profile is easier to recognize and does not
  improve message boundaries or reliability for this project;
- L2CAP CoC adds Android compatibility and lifecycle complexity that the
  settings traffic does not justify;
- Bluedroid has a larger feature and memory footprint than this single-link
  use case requires.

## Architecture

### ESP32-S3

USB host initialization, HID interface enumeration, and the dedicated
ESP32-S3-to-RP2040 HID link remain higher priority than BLE. The BLE subsystem
starts only after USB host startup recovery reaches its complete state. It uses
a separate low-priority task and bounded queues.

HID callbacks never call NimBLE, wait for GATT work, allocate BLE messages, or
take a BLE-owned lock. They publish compact records to the existing controller
state and HID paths. BLE reads state changes later through its own queue.

`StateProtocolRoute` gains one BLE route in addition to the RP2040 and direct
UART routes. All routes use the same command parser, event journal, controller
storage, validation, and transaction logic. No second BLE-specific settings
protocol is introduced.

NimBLE is configured with only one connection and the minimum required mbufs.
Internal and DMA-capable heap watermarks are exposed through diagnostics. BLE
qualification is not complete until the whole powered hub can be removed and
enumerated again while BLE is connected, without an allocation failure.

If USB host reports an endpoint/control-pipe allocation failure or begins a
whole-root recovery, physical HID wins: the controller disconnects BLE, stops
advertising, releases BLE transport buffers, and completes USB recovery. BLE
becomes available again after USB recovery completes, and the foreground
Android app reconnects automatically. This disruption is allowed only on the
explicit USB recovery path, never during normal mouse or keyboard reports.

### Android

Android gains `BlePm1Duplex`, which implements the same byte-oriented
`Pm1Duplex` contract as USB serial. `Pm1Client`, `DeviceRepository`, event
parsing, controller-authoritative snapshots, and screens remain transport
independent.

The Android connection manager scans and connects only while the application
is in the foreground. Closing the application releases the BLE connection; it
does not install a permanent foreground service or persistent notification.
Opening the application scans for the saved bonded controller and reconnects
automatically.

The Wi-Fi transport, Wi-Fi connection store, Wi-Fi UI, network-access PM1
command, ESP Wi-Fi source files, and now-unused Android permissions are removed.
The generic `Pm1Duplex` abstraction remains because both USB and BLE use it.

## Pairing and owner security

The controller stores at most one BLE owner.

When there is no owner, the controller does not stay discoverable. Holding the
runtime `BOOT` button for at least two seconds and less than five seconds opens
a 60-second pairing window. A two-second hold does not permit a new owner while
an owner already exists.

Pairing uses BLE Secure Connections with bonding. Because the board has no
trusted display or keypad, the BLE association cannot provide numeric
comparison. Physical access to the button and the short pairing window are the
authorization ceremony. The application must describe this clearly and must
not claim cryptographic MITM protection beyond what the association model
provides.

The first peer that completes bonding during the window becomes the owner. Its
bond and identity information are persisted in NVS, the window closes
immediately, and further pairing attempts are rejected. In normal operation,
the controller accepts a GATT session only when the link is encrypted and the
resolved peer identity matches the stored owner.

Normal owner advertising permits the bonded Android device to reconnect but
does not permit another peer to pair or issue commands. Random custom 128-bit
service and characteristic UUIDs reduce accidental discovery but are not
treated as a security boundary.

There are two owner-reset paths:

1. the connected owner confirms an explicit reset action in Android and sends
   the authenticated opaque reset command over the encrypted BLE session;
2. holding `BOOT` for at least five seconds performs physical recovery.

An owner reset disconnects the peer, deletes only BLE owner and bond data, and
opens a new 60-second pairing window. It does not erase profiles, binds,
presets, firmware state, archives, or game settings. The BLE owner-reset
command is not accepted from UART or the RP2040 route.

If Android application data is cleared while the Android system bond remains,
the application can rediscover the bonded controller. If the phone-side bond
is deleted or the phone is unavailable, physical five-second recovery is
required.

## BLE data transport

The GATT service contains an Android-to-controller write characteristic and a
controller-to-Android notification characteristic. Their UUIDs and all new
wire identifiers are random/opaque and are recorded only in the shared source
table required by the two implementations.

Android uses GATT Write With Response. The duplex layer divides the existing
PM1 byte stream into writes that fit the negotiated ATT MTU. The ESP appends
the received bytes to a bounded route input buffer and passes complete PM1
lines to the existing parser. Notification boundaries are not PM1 message
boundaries; Android restores the byte stream and lets the existing line parser
consume it.

BLE adds no human-readable commands. Existing PM1 event sequencing,
acknowledgement, retry, validation, maximum line size, archive chunking, and
checksums remain authoritative. On disconnect, both sides discard incomplete
lines and reset the BLE route so bytes from separate sessions cannot combine.

The BLE outbound scheduler uses these priorities:

1. direct command replies and transaction-control responses;
2. physical key/button capture events used to assign binds;
3. confirmed authoritative parameter and context events;
4. coalescible telemetry and session console output.

Direct replies and capture events are never coalesced. Repeated state snapshots
may be replaced by the newest snapshot for the same subject. Console and
telemetry may be dropped under pressure. No BLE queue may block or backpressure
the physical HID path.

The target foreground latency, measured from an Android action to the confirmed
controller response, is p95 at or below 50 ms and p99 at or below 100 ms under
normal radio conditions. Android does not predict a final value or use a fixed
delay; it updates authoritative UI state from the controller reply/event.

## Concurrent clients and transactions

The PC and bonded Android owner may be connected simultaneously. Ordinary hot
commands are serialized by the controller in arrival order. After applying a
command, the controller publishes the resulting authoritative state to every
subscribed route. A UI therefore converges on the controller result instead of
oscillating through locally predicted values.

Archive import, archive restore, full save, and profile-firmware transfer have
one route owner for the entire transaction. A competing mutating transaction
receives the existing opaque busy/error result. Read-only status and event
delivery continue where safe. The controller stages an upload, validates part
order, size, checksum, schema, and context, and commits it atomically only after
the final validation succeeds.

Disconnecting the owning route cancels and clears its staging area and releases
the transaction owner. A partial upload is never applied. Disconnecting BLE
does not interrupt HID, scripts, UART control, or the controller's active
profile.

After every BLE reconnect, Android requests a complete controller snapshot
before enabling mutating UI. It does not restore a presumed state from local
storage. Local Android storage may remember connection identity and UI-only
preferences, never controller settings.

## Failure handling

- Unauthorized, unencrypted, or non-owner GATT access is rejected before PM1
  parsing.
- Malformed, oversized, or incomplete input resets only the BLE route and
  returns the opaque protocol error when a reply is safe.
- A command timeout fails that Android operation; the client does not show an
  unconfirmed value.
- BLE disconnect clears pending Android operations and partial input. A later
  reconnect obtains a fresh snapshot.
- Event sequence gaps use the existing acknowledgement and journal replay
  mechanism. If replay is no longer possible, Android requests a full snapshot.
- Queue pressure drops/coalesces only the allowed telemetry/state classes and
  increments visible diagnostics.
- USB memory pressure or root recovery suspends BLE and prioritizes successful
  HID enumeration.
- A reset or power loss during an owner NVS update leaves either the previous
  valid owner record or no owner; a checksum/versioned record prevents a
  partially written identity from being trusted.

## Verification

### Automated tests

- Pairing state-machine tests cover two-second entry, five-second reset,
  60-second expiry, button debounce, one-owner enforcement, reset scope, and
  timer wraparound.
- Security tests reject unencrypted, unbonded, wrong-owner, UART-originated
  owner reset, and pairing outside the physical window.
- Duplex tests cover minimum/default/larger ATT MTUs, arbitrary fragmentation,
  multiple PM1 lines per write, partial lines, oversize input, reconnect, and
  notification reassembly.
- Queue tests prove that replies and capture events survive pressure, state is
  coalesced only by subject, telemetry may drop, and no producer waits on BLE.
- Route tests cover simultaneous PC/BLE hot commands, authoritative broadcast,
  single-owner long transactions, busy responses, disconnect cancellation, and
  atomic commit.
- Android tests cover permission handling, scan timeout, bonded reconnect,
  rejected foreign devices, foreground lifecycle, snapshot-before-mutation,
  and USB/BLE use of the same repository behavior.

### Real hardware

Use the powered four-port hub with Corsair Sabre Pro and Bloody Naraka
Bladepoint Edition. Test with the RP2040 presenting the existing G502-compatible
USB device to Windows.

Run all of the following with BLE disconnected, connected, and connected while
the PC control route is active:

- boot with both devices already connected;
- enumerate with mouse/keyboard connected in either order;
- 100 unplug/replug cycles for each device and for the whole hub;
- unplug while holding a keyboard key or mouse button;
- spam Num Lock, Caps Lock, and Scroll Lock while continuously typing;
- one hour of 1000 Hz mouse traffic, typing, hot-parameter changes, bind
  capture, and context switching;
- 100 foreground application open/close and BLE reconnect cycles;
- owner rejection from a second phone, app reset, physical reset, and new-owner
  pairing;
- interrupted archive transfers at every phase followed by snapshot validation.

Record internal free heap, largest internal block, DMA-capable heap, queue high
watermarks, HID report age, event gaps, retries, reconnect time, and hot-command
latency.

## Acceptance criteria

- No `ESP_ERR_NO_MEM`, controller reset, watchdog, stuck key/button, or frozen
  keyboard/mouse occurs.
- HID critical queues report zero drops, and BLE never raises the physical HID
  report-age budget.
- Bloody reliably initializes and reinitializes, including during active BLE.
- LED-key spam and simultaneous typing do not stop keyboard input.
- Hot-command latency meets p95 <= 50 ms and p99 <= 100 ms.
- A non-owner cannot pair, open an accepted command session, reset the owner, or
  mutate controller state.
- Interrupted long operations leave the previous complete controller state.
- Android always converges to a fresh controller snapshot after reconnect.
- PC and Android simultaneous control does not produce UI context oscillation
  or stale confirmed values.
- The rejected Wi-Fi implementation and every path made unused by its removal
  are absent from the final project.
