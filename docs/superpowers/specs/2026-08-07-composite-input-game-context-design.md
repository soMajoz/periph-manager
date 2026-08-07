# Composite input interfaces and game context design

## Status

Approved design for implementation. The first release targets two game contexts:
`RUST` and `APEX`.

## Goals

- Preserve the existing Logitech-compatible mouse interface and the hidden PM1
  vendor interface byte-for-byte at the protocol level.
- Add keyboard and gamepad/joystick HID interfaces without changing the serial
  selector, the generated serial format, or the PM1 transport.
- Keep the ESP32-S3 as the only authority for active game, input mode, active
  profile, and runtime state.
- Let the desktop client select a game from one dropdown on the Rust screen;
  there is no separate Apex navigation tab.
- Store Rust and Apex profile firmware independently using transactional A/B
  slots so an update for one game cannot replace the other game's package.
- Keep the keyboard interface present for future use without generating key
  presses in the first release.

## Non-goals

- Do not copy the host-side random input worker from `Downloads\\67\\6767` into
  firmware. It is not a firmware protocol or a deterministic input model.
- Do not change the VID/PID, product/serial strings, `4B` serial suffix, or the
  PM1 vendor usage and report sizes.
- Do not make the desktop client a second source of live state.
- Do not persist live desktop logs or profiles to local desktop files.

## USB topology

The RP2040 bridge exposes four HID interfaces in this fixed order:

| Interface | Role | First-release behavior |
| --- | --- | --- |
| MI_00 | Logitech-compatible mouse | Existing report and endpoint remain unchanged |
| MI_01 | PM1 vendor channel | Existing usage `0xFF00/0x0002`, interrupt IN/OUT, and 20-byte transport remain unchanged |
| MI_02 | Boot keyboard | Enumerates with a standard boot report; emits an all-zero report only |
| MI_03 | Generic gamepad/joystick | Enumerates with buttons and axes; receives translated motion only in joystick mode |

The new interfaces use dedicated interrupt IN endpoints and independent report
queues. PM1 command replies and unsolicited event fragments always have
priority over optional keyboard/gamepad reports. A full report is copied into a
queue before the USB callback returns; no UART or profile operation runs inside
the HID callback.

The existing hidden-channel discovery continues to select MI_01 by vendor usage
and the generated serial. The presence of MI_02/MI_03 must not make the mouse or
gamepad HID paths appear as controller candidates to the desktop client.

## Controller state and commands

The ESP32-S3 owns these values:

```text
active_game: rust | apex
input_mode: mouse | joystick
active_profile[rust]
active_profile[apex]
runtime[rust]
runtime[apex]
```

The PM1 command channel adds:

```text
SET ACTIVE_GAME RUST
SET ACTIVE_GAME APEX
SET INPUT_MODE MOUSE
SET INPUT_MODE JOYSTICK
```

Commands are serialized with profile writes. A successful change returns
`PM1 PARAM_OK ...` and schedules one `metadata`/`runtime` event containing the
authoritative value. A rejected command leaves the old state active and emits a
typed `error` event. Rapid game changes are coalesced to the latest requested
game, just like rapid profile changes.

Runtime event extensions are base64-safe and backwards-compatible:

```text
PM1 EVENT boot=<id> seq=<n> type=runtime mode=change \
  game=rust input=mouse enabled=1 streaming=0 active_b64=<...> \
  crouch=0 k_crouch=0 k_ads=0

PM1 EVENT boot=<id> seq=<n> type=metadata changed=game \
  game=apex input=joystick
```

Legacy commands remain available for older clients. The desktop client uses
legacy `T` only for explicit resynchronization or when a legacy firmware is
detected; normal operation is event-driven.

## Game-scoped storage

The existing transactional archive and PMFW mechanisms are retained, but their
keys and paths are namespaced by game:

```text
/littlefs/pm-state-rust-a.json
/littlefs/pm-state-rust-b.json
/littlefs/pm-state-apex-a.json
/littlefs/pm-state-apex-b.json
/littlefs/profile-fw-rust-a.pmfw
/littlefs/profile-fw-rust-b.pmfw
/littlefs/profile-fw-apex-a.pmfw
/littlefs/profile-fw-apex-b.pmfw
```

NVS metadata stores the active slot for each namespace. Uploads always target
the inactive A/B slot of the selected game, validate length, CRC, PMFW parsing,
and available LittleFS space, then atomically flip that game's active slot.
Switching `active_game` never copies or rewrites the other game's archive.

## Desktop UI

- Rename the navigation label `CONTROL` to `RUST`.
- Keep a single game-control page. Its title control is a compact dropdown with
  exactly `RUST` and `APEX` in the first release.
- The selected game is read from ESP32 events and controls which profile list,
  module values, firmware metadata, and runtime snapshot are displayed.
- Add a general `SETTINGS` page with a Mouse/Joystick selector. The selector is
  a command request; the displayed value is replaced only after the ESP32
  confirms it.
- The keyboard interface is not exposed as an active setting yet; it is shown
  only in diagnostics as enumerated/idle.
- Keep the existing in-memory console and log event types. Add game/mode
  changes, acknowledgements, queue overflow, and resync records.

## Compatibility and failure handling

- A bridge that reports only two interfaces remains usable in mouse/PM1 mode;
  joystick selection is disabled with an explanatory status.
- If the ESP32 does not advertise the new commands, the desktop client keeps
  the legacy Rust behavior and never pretends that a game/mode change succeeded.
- If a new HID queue fills, drop only the optional output report and emit a
  diagnostic counter; never drop PM1 replies or corrupt a mouse report.
- Reconnect clears subscriptions and obtains a fresh game-scoped snapshot.

## Verification gates

1. Unit tests for descriptor interface count, endpoint uniqueness, and unchanged
   MI_01 usage/report sizes.
2. Protocol tests for game/mode commands, ACK/event ordering, coalescing, and
   legacy fallback.
3. ESP32 tests for independent Rust/Apex A/B metadata and atomic activation.
4. RP2040 build with `-std=c11 -Wall -Wextra -Werror` and a descriptor dump.
5. Desktop tests showing that switching games changes the executed profile and
   that a rejected command leaves the previous game visible.
6. Hidden-channel no-touch tests and a manual Windows enumeration check for all
   four interfaces.

