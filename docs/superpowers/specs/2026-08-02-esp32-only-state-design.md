# ESP32-Only State Design

## Status

This document supersedes the local-cache and manual-sync parts of the earlier ESP32 persistence designs. The existing archive, CRC-32 validation, LittleFS dual-slot storage, and project-local firmware remain part of the design.

## Goal

The ESP32-S3 is the only persistent store for Peripheral Manager. The desktop application must not write remembered settings to LocalAppData or another persistent location.

The ESP archive contains every item the program remembers:

- control settings, selected profile, weapon modules, all binds, profile order, and custom profile names;
- raw imported SARA script;
- encrypted Macro Vault index and all macro-pack files;
- saved presets.

## Startup and Connection

The application starts with default in-memory state only. No previous state is read from the PC.

When a controller connects, the application requests PM1 device capabilities:

1. A valid active archive is downloaded, checked, restored into temporary runtime storage, then loaded into the UI, SARA engine, Macro Vault, presets, and runtime bind dispatcher.
2. An empty ESP receives the current in-memory state automatically. This supports a first-ever device connection without using an old local cache.
3. An incompatible device keeps its existing HID behavior but is reported as requiring the persistence firmware; it never causes a local restore or write.

If a device disconnects, the current session can continue using its in-memory values, but those values are not durable until a compatible ESP reconnects and completes the automatic synchronization.

## Automatic Save Rules

Every remembered change creates a new synchronization revision while a compatible device is connected:

- assigning, clearing, or changing any bind;
- changing sensitivity, ADS, FOV, crouch, humanizer, aim-related, weapon-module, or preset settings;
- selecting, reordering, or renaming a profile;
- loading a new SARA script;
- importing or deleting a macro pack;
- creating, replacing, or deleting a preset.

The application writes the final state of a slider interaction after a 300 ms quiet period, rather than emitting a flash write for every rendered pointer frame. This does not discard the final user value. One background transfer runs at a time. A change made while transfer is active increments the revision and automatically starts one more full export after the active transfer succeeds.

The connection card shows a non-interactive state line: RESTORING, SAVING, SYNCHRONIZED, TEMPORARY CHANGES, UPDATE FIRMWARE REQUIRED, or a precise error. There are no manual save or restore controls.

## No Persistent PC Storage

SavedControlState no longer reads or writes control-state.json. PresetStore keeps its collection in memory. Macro Vault and restored SARA source use a unique temporary session directory so existing parsers can still read files. The temporary directory is removed at normal application exit and previous session directories are cleaned at the next startup. It is not used as a backup, recovery source, or cross-launch state.

On a device restore, the SARA source and encrypted macro files are written only inside that temporary session directory. The desktop archive builder reads those files while the application is running. No path inside a portable archive can escape the temporary storage root.

## Device Archive and Firmware

The desktop archive is a versioned JSON document with Base64 binary fields and CRC-32 transport validation. It uses two LittleFS slots, pm-state-a.json and pm-state-b.json. The firmware stores only an active slot pointer, archive length, CRC-32, and format version in Preferences.

During export, firmware writes the inactive slot, calculates its CRC-32, validates exact length, and only then switches the Preferences pointer. An interrupted or invalid upload retains the previously active export. Existing M, P, and R command behavior is unchanged.

The firmware source is tracked at firmware/ESP32S3_Corsair_Recoil/ESP32S3_Corsair_Recoil.ino within this project.

## Failure Rules

| Situation | Required result |
| --- | --- |
| ESP has a valid archive | Restore it automatically before the link is marked synchronized. |
| ESP has no archive | Upload current in-memory defaults or active session state automatically. |
| Restore fails validation or parsing | Keep the current in-memory state; do not write any PC persistence. |
| Archive is too large | Keep current in-memory state and show required versus available bytes. |
| Transfer disconnects or times out | Preserve the ESP active slot, retain the current session revision, and show the failure. |
| A new value changes during transfer | Queue one later archive with the newest revision. |
| App exits while disconnected | The unsynchronized in-memory session state is intentionally not retained. |

## Verification

Desktop tests prove that startup ignores pre-existing LocalAppData files, an active ESP archive wins on connect, an empty ESP receives current memory state, each state change produces one queued revision, slider changes coalesce, presets round-trip with SARA and Macro Vault, and no restored file escapes the temporary session root.

Firmware tests prove valid archive reporting, safe interrupted upload behavior, active-slot preservation, archive download integrity, and unchanged M, P, and R responses. No physical board is flashed until desktop and firmware builds pass.
