# ESP32-S3 State Persistence Design

## Goal

Make the ESP32-S3 the portable, persistent copy of a Peripheral Manager setup. A manual export stores the complete recoverable state: control settings, weapon profile settings, binds, profile order and custom names, the source SARA script, and every Macro Vault file. A restore recreates that state on another or freshly installed PC.

## Current Context

The desktop application currently serializes `SavedControlState` to LocalAppData, keeps only the path to the imported SARA script, and stores Macro Vault files locally. The ESP32 firmware currently accepts movement and health commands only (`M`, `P`, and `R`) and has no non-volatile file storage.

LocalAppData remains an automatic working cache. It is not erased during this work: the ESP copy is the portable export and restore source. This avoids silently replacing unsaved desktop changes when a controller is connected.

## Approaches Considered

1. **LittleFS archive with a transactional active slot — selected.** A versioned archive holds every exported item and its manifest. The firmware writes to the inactive slot, validates a checksum, then switches a tiny metadata pointer. A completed prior export remains recoverable if cable power is lost mid-transfer. The desktop application checks device capacity before writing.
2. **NVS-only settings.** This is compact but cannot safely hold arbitrary script and Macro Vault files; it violates the requirement to preserve everything.
3. **Only compiled weapon profiles.** This would be smaller and faster but cannot reconstruct imported SARA source or macro packs, so it is rejected.

LittleFS is the appropriate storage for the sizeable archive; NVS is reserved for the tiny active-slot metadata. Espressif documents NVS as appropriate for small key/value configuration and recommends a filesystem for larger data. The firmware uses the board's actual available LittleFS capacity rather than assuming a flash size. [ESP32-S3 storage guidance](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-guides/file-system-considerations.html), [Arduino ESP32 partition tables](https://docs.espressif.com/projects/arduino-esp32/en/latest/tutorials/partition_table.html)

## Portable Archive

The desktop app creates one deterministic UTF-8 JSON archive with this envelope:

```text
PeripheralManagerExport {
  format_version: 1,
  created_at_utc: RFC 3339 timestamp,
  control_state: SavedControlState,
  sara_script: optional { original_file_name, utf8_contents },
  macro_vault: {
    index_pvault: optional bytes encoded as Base64,
    pack_files: [{ relative_path, bytes encoded as Base64 }]
  }
}
```

The existing encrypted Macro Vault files are copied as opaque bytes; their encryption format and contents are not changed. The archive deliberately does not retain machine-specific source paths. On import, the SARA source is restored to the application data directory and `sara_script_path` points to that restored local copy. Pack paths are validated as relative paths within `MacroVault/packs` before restoring them, so an archive cannot write outside the application data directory.

The app measures the exact serialized archive length and a CRC-32 checksum before transfer. The JSON representation is intentionally first-version simple and inspectable; format versioning allows a future compact binary representation without breaking v1 devices.

## Serial Protocol

Existing one-line mouse commands remain unchanged. Persistence uses a separate framed command family so binary payload never shares the movement parser:

```text
Q                          -> PM1 CAPS <littlefs_total> <littlefs_free> <active_length> <active_crc>
W <length> <crc32>         -> PM1 READY <slot>
D <base64-chunk>           -> PM1 NEXT <received>
E                          -> PM1 SAVED <length> <crc32>
G                          -> PM1 DATA <length> <crc32>, followed by base64 chunks and PM1 END
X                          -> PM1 ERROR <code> <detail>
```

`D` payload chunks are bounded to keep serial lines below the firmware command-buffer limit. The ESP streams decoded bytes into the inactive slot, calculates CRC-32 while writing, and rejects a mismatched length or CRC on `E`. Only after validation does it save the active-slot pointer in Preferences/NVS. A failed, timed-out, or disconnected export leaves the current slot active. The app aborts on any unexpected reply or timeout, shows a specific error, and retains its local state.

The protocol exposes `CAPS` first. Export is disabled if the archive plus the unchanged active archive cannot fit in the filesystem. The interface states the required and available bytes instead of attempting a partial write. Restore verifies schema version, archive CRC, JSON parsing, and every contained path before replacing local files. A restore failure leaves the existing local cache unchanged.

## Firmware Changes

`ESP32S3_Corsair_Recoil.ino` will:

- mount LittleFS at startup and report a clear storage error through `Q` if mounting fails;
- reserve `/pm-state-a.json` and `/pm-state-b.json` as the two transactional archive slots;
- use Preferences namespace `periphmgr` to record the active slot, length, CRC-32, and format version;
- add a bounded command parser and upload state machine independent of movement command processing;
- expose `Q` capability, `W` begin, `D` data, `E` finalize, and `G` download commands;
- never modify USB HID descriptors or recoil movement behavior.

The Arduino build must use a partition scheme that supplies LittleFS capacity. The firmware reports the actual size after flash, so the desktop app never relies on a guessed ESP32-S3 flash size. Flashing a new partition table can erase the device storage; the implementation will not flash any connected board automatically.

## Desktop Changes

The Rust app will introduce a focused persistence module that owns archive construction, validation, and LocalAppData restore. `BusInterface` gains request/reply and chunk-stream operations with finite timeouts while retaining the current fire-and-forget movement path. The connection UI gains two explicit actions only when a compatible controller is attached:

- **SAVE TO ESP**: exports the current complete archive after a successful capacity check.
- **RESTORE FROM ESP**: downloads, validates, and atomically restores the archive after confirmation because it replaces the local working cache.

The app will rescan the restored SARA file immediately, reload the Macro Vault listing, sanitize `SavedControlState`, and refresh the selected profile without requiring a restart. No automatic save is performed for individual UI changes; writing flash only on the explicit export limits wear and makes the state transition clear.

## Error Handling and Recovery

| Situation | Result |
| --- | --- |
| Controller is not compatible | Export and restore are unavailable; the current connection remains usable for movement commands. |
| LittleFS cannot mount | Firmware returns an explicit storage error; no data is written. |
| Archive is too large | Desktop app blocks the operation before `W` and shows required versus available bytes. |
| Cable disconnects, timeout, or CRC differs | New inactive slot is discarded or ignored; the previous active export remains available. |
| Restore archive is malformed or unsupported | Desktop app rejects it before replacing local files. |
| A restored file path escapes the vault root | Desktop app rejects the archive. |

## Verification

Desktop tests cover deterministic archive creation, state round-tripping, SARA source restoration, opaque Macro Vault file preservation, traversal rejection, capacity boundary checks, CRC mismatch rejection, and legacy LocalAppData compatibility. Serial-protocol tests use a fake controller stream to cover success, timeout, interrupted upload, and invalid replies.

Firmware verification uses a serial monitor or test harness to exercise each protocol command, confirms interrupted upload retains the previous active slot, checks a restored archive CRC against the exported CRC, and confirms `M`, `P`, and `R` retain their current responses. Build verification uses the existing ESP32-S3 Arduino FQBN and `cargo test` plus `cargo build` for the desktop app.

## Out of Scope

- Automatic flashing or erasing of a physical ESP32-S3.
- Executing macro packs on the ESP32-S3; it remains a persistence device and HID controller.
- Changing the existing Macro Vault encryption format.
- Synchronizing settings automatically in the background or overwriting unsaved desktop changes on controller connection.
