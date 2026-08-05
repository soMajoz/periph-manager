# PMFW Desktop Migration and System Hygiene Design

**Date:** 2026-08-05  
**Status:** Approved direction; implementation pending

## Goal

Make PMFW the only profile source shared by the Android application, desktop
application, and ESP32 controller, while removing the abandoned SARA/Lua
path and preserving the controller-first state model.

## Scope

This migration includes the desktop PMFW decoder and transfer protocol, removal
of SARA from the desktop UI/runtime/archive/CLI, and the system-hygiene work
reported in the previous walkthrough. The walkthrough's claimed test/build
counts are acceptance criteria to verify independently, not assumed evidence.

## Architecture

The ESP32 remains authoritative for the active PMFW package and runtime state.
On connection, the desktop requests and validates the package through PM1
`F`; profile cards, module availability, and the active profile are derived
from the validated package and controller parameters. PMFW uploads use the
existing transactional `U`/`X`/`Y` sequence and are validated before activation.

The desktop no longer parses Lua or restores SARA files. Device archives retain
control settings, presets, and macro-vault data but ignore the legacy
`sara_script` field during migration. The Android parser, Rust desktop parser,
and ESP32 parser must agree on header, CRC, profile metadata, capabilities, and
pattern layout.

## System-hygiene requirements

1. **Kinematic engine:** retain deterministic low-frequency Kinematic Tremor
   and Fitts-law convergence damping; remove generic white-noise/random-jitter
   generators from host and ESP32 paths. The implementation must remain readable
   and must not use source obfuscation.
2. **RP2040 identity:** use the FNV-1a avalanche serial mixing scheme and keep
   the No-Touch serial namespace `157832%04X4B`. Build the bridge with strict C11
   settings and treat compiler warnings as errors for the release check.
3. **Host handles:** preserve transactional handle release after sync/transfer,
   automatic `ensure_attached()` before later commands, and no write handle to
   rejected physical devices.
4. **Release hardening:** keep fat LTO, one codegen unit, panic abort, symbol
   stripping, and compiler path remapping. Do not add manual binary obfuscation.
5. **Verification:** rerun host tests, No-Touch tests, PMFW parser/transfer tests,
   clean desktop release build, and RP2040 firmware build. Report actual counts
   from fresh commands; do not copy prior agent claims without evidence.

## Data flow

```text
ESP32 active PMFW
      │ PM1 F / validated CRC
      ▼
Desktop PMFW decoder ──► profile catalog + capability matrix + module UI
      │ PM1 S / archive / U-X-Y
      ▼
ESP32 runtime configuration and active profile
```

The RP2040 HID bridge is only a transport intermediary. Its MI_01 long vendor
collection remains report ID `0x11`, 20 bytes total, with the PM1 fragment in the
19-byte payload. Direct CH343/ESP32 serial uses the same PM1 line protocol.

## Compatibility and migration

- Built-in profile IDs use the shared explicit module matrix; stale PMFW
  capability bits cannot re-enable unsupported attachments.
- Unknown custom profiles use validated PMFW capabilities and remain
  conservative when no capability data exists.
- `T1_SMG` is excluded from selectable profile catalogs.
- A legacy device archive can be decoded, but its `sara_script` bytes are
  discarded and never written to a temporary Lua directory.
- The old SARA tab, import worker/modal, CLI validation command, archive file
  helpers, and SARA-only tests are removed rather than hidden behind no-op
  placeholders.

## Acceptance criteria

- Desktop and Android display the same validated PMFW profile set and module
  availability for a given controller package.
- No SARA/Lua importer, `SaraScriptEngine`, `sara_script` archive behavior, or
  SARA UI strings remain in the desktop release binary or active source paths.
- `cargo test --all-targets` passes with a fresh run; the exact test count is
  recorded in the handoff.
- The No-Touch suite proves that physical Logitech devices are rejected before
  any write-capable handle is opened.
- The desktop release build succeeds from a clean target directory and its
  strings do not contain removed overlay/SARA UI labels.
- The RP2040 bridge builds under the configured C11/warning policy and emits a
  fresh UF2 artifact. Flashing remains a separate, explicitly authorized step.

## Non-goals

- Do not flash the RP2040 or ESP32 automatically.
- Do not restore the abandoned SARA implementation as a fallback.
- Do not reset or discard unrelated user changes already present in the shared
  working tree.
