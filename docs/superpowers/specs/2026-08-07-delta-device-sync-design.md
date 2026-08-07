# Delta device-state synchronization

## Problem

The desktop currently treats every successful `persist_control_state()` call as
an archive mutation. That includes a boolean toggle, a numeric parameter, a
module flag, and active-profile selection. `DeviceSyncController::mark_changed`
then schedules a complete `DeviceArchive` serialization and `W/D.../E` upload.
The archive also contains a creation timestamp, so serializing an equivalent
state produces a different CRC and cannot be skipped by content comparison.

## Goals

- Keep the ESP32-S3 as the authoritative live-state owner.
- Persist hot controls without rewriting the full archive.
- Coalesce rapid edits and profile selections while preserving the last value
  for each key.
- Write an archive only when archive-owned data really changed, or when the
  user explicitly requests a full save.
- Preserve restore behavior across reconnects and firmware versions.
- Keep all transport data in memory and retain the existing No-Touch behavior.

## State ownership

Hot state is stored as individual controller parameters and updated with `S`:

- global numbers and flags;
- global binds;
- per-profile module values and binds;
- the active profile;
- profile order and display names when the controller runtime consumes them.

Archive state is the larger, less frequent payload:

- method-pack/vault files;
- saved presets;
- any future opaque archive-owned data;
- a canonical copy of the control state for backward compatibility.

The archive remains a recovery snapshot. It is not rewritten for a hot edit.

## Desktop change pipeline

`DeviceSyncController` receives a typed change set instead of a single dirty
revision:

```text
Hot(key, value)       -> coalescing parameter queue -> S key value
Archive               -> debounced archive-dirty revision -> W/D.../E
Profile selection     -> Hot("active_weapon", value)
Explicit full save    -> Archive, regardless of hot queue state
No-op                 -> nothing sent
```

The hot queue is keyed by parameter name. A rapid sequence such as
`true -> false -> true` leaves only the final value, while different keys are
all retained. A profile-selection queue has the same last-value semantics.
The writer serializes commands on the existing transport session and waits for
`PARAM_OK` plus the corresponding controller event before reporting success.

An archive worker is never started for a hot-only change. If a structural
archive change and hot changes occur together, the hot queue is drained first;
the archive snapshot is built from the latest state and uploaded once.

## Reconnect and restore

On attach the desktop loads the archive and the controller hot-parameter map.
Hot values from `L` override the archive snapshot before the UI is restored, so
an edit persisted with `S` cannot be rolled back by an older archive. Missing
hot keys fall back to the archive for legacy controllers. The desktop then
subscribes to events and treats the ESP32 event state as authoritative.

For a first upload, the archive is written once and the hot map is populated
with the current state. Subsequent hot edits use only `S`.

## Archive identity and no-op protection

Archive serialization gets a stable canonical representation for identity
checks. `created_at_utc` is metadata and is excluded from the CRC/hash used to
decide whether an upload is necessary. Before `W`, the client compares the
canonical archive hash with the controller-reported active CRC when available.
An unchanged archive is acknowledged locally without a transfer.

## Firmware considerations

- Existing `S`, `L`, `W/D/E`, and event commands remain compatible.
- `S` continues to commit individual NVS keys; repeated values are ignored
  before writing and event emission.
- Runtime persistence remains coalesced for active profile and pause state.
- No NVS or LittleFS erase is introduced.
- The RP2040 bridge only transports the command/event streams; it does not
  interpret archive ownership.

## Verification

Required tests cover:

1. hot bool/number/bind/module changes never call archive upload;
2. active-profile selection emits only `S active_weapon` and its event;
3. rapid edits coalesce per key and preserve the latest value;
4. archive/vault/preset changes still produce one debounced full upload;
5. equivalent archives have the same identity despite different timestamps;
6. reconnect merges `L` over an older archive and falls back for missing keys;
7. a hot change during an archive transfer is applied after the transfer;
8. legacy controllers without event support retain the existing fallback;
9. hidden HID No-Touch and COM integration tests remain green;
10. transport logs show no archive transfer for hot-only edits.

