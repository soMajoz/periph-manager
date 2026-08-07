# Memory-Only Diagnostic Console

## Goal

Add a `CONSOLE` dashboard tab that shows the complete diagnostic history of
the desktop controller for the current process lifetime. The console must be
useful for diagnosing hidden HID, direct COM, ESP32 state, RP2040 bridge,
profile activation, synchronization, and UI errors without creating or
reading any diagnostic files.

## User experience

The console uses the existing dark dashboard language: a bordered card,
small blue metadata labels, the existing typography, and the same custom
scrollbar used by profile and control cards. The header contains the current
link, entry count, `CLEAR`, and an auto-scroll toggle. Filter chips expose
`ALL`, `TX`, `RX`, `INFO`, `WARN`, and `ERROR` without changing the stored
history.

Rows show elapsed time from application start, source, direction/severity,
and the full diagnostic text. Long protocol lines wrap inside the card; the
card scrolls instead of expanding the window. A newly opened console starts
at the newest entry when auto-scroll is enabled. Closing the application
discards the history.

## Architecture

`ConsoleLog` owns a bounded `VecDeque<ConsoleEntry>` behind an
`Arc<parking_lot::Mutex<_>>`. The cap is 4096 entries; inserting beyond the
cap drops the oldest entry. `ConsoleEntry` contains a monotonic sequence,
elapsed milliseconds, `ConsoleSource` (`Ui`, `Sync`, `Profile`, `Hid`,
`Serial`), `ConsoleKind` (`Tx`, `Rx`, `Info`, `Warn`, `Error`), and text.

The same log handle is passed to `BusInterface`, `DeviceSyncController`, and
the dashboard. Logging is non-blocking for transport semantics: a short
mutex acquisition protects only the in-memory append, and a full log must
never prevent a command or response from completing.

## Coverage

- `BusInterface`: every outgoing command and incoming protocol line, with
  transport source and direction;
- attach, detach, reconnect, abort, and transport faults;
- device-sync stages, profile queue/coalescing, cancellation, confirmation,
  archive transfer progress, and failures;
- dashboard profile selection, bind activation, pause/running updates, and
  validation errors.

Payloads are retained verbatim for diagnostics, including PMFW identifiers
with spaces. No log entry is written to `runtime_storage`, LocalAppData,
the vault, or any other filesystem location.

## Testing

Tests cover insertion order, the 4096-entry bound, filtering, clear behavior,
monotonic sequence/timestamps, and the absence of file output. Transport
tests verify that representative TX/RX/error events are published while
existing hidden-channel and No-Touch tests remain unchanged.

