# Device Synchronization Modal

## Problem

Connecting, restoring, and saving controller state hold the serial transport mutex while a background worker exchanges PM1 commands. The desktop renderer also reads the transport state through the same mutex, so the native window can stop repainting during a transfer. The existing status line does not clearly communicate that work is in progress.

## User Experience

Connecting to a controller, restoring its state, and importing a SARA Lua script each open one centered modal dialog over a dimmed dashboard. The dialog blocks dashboard actions but continues to repaint.

Ordinary configuration changes, including binds, module options, sensitivity values, FOV, profile order, and presets, stay in the automatic non-blocking export queue. They never open the modal or disable the dashboard.

The dialog contains:

- a concise phase label;
- a short explanation of the current action;
- an animated progress bar while the total byte count is not known;
- byte progress once an archive header or export size is known;
- a success state that closes automatically after a brief visible confirmation;
- an error state that remains visible until the user closes it.

The phases are `Checking controller`, `Restoring controller state`, `Preparing state archive`, and `Saving controller state`.

## Technical Design

`TelebotDashboard` owns a cached connection flag and never locks `SharedBus` while rendering or polling a scheduled export. It updates the flag only after a successful attach or a completed failure/disconnect result.

`DeviceSyncController` owns an `Arc<Mutex<SyncProgress>>` shared with the worker. The worker updates the phase before each PM1 boundary and reports transferred/total bytes from the archive reader and writer. Only connection-triggered synchronization makes its modal active. The dashboard takes a lock only on this small in-memory progress object, then renders a snapshot.

`BusInterface` adds progress-reporting variants for archive load and save. Existing public methods delegate to these variants with a no-op callback, preserving current behavior and tests.

SARA imports use a separate worker and the same modal treatment, with `Importing SARA Script`, success, and error states. A successful result changes either modal to a brief success view and then closes it automatically. A failed result changes it to an error view with a `CLOSE` button. No dashboard input is accepted while either modal is open.

## Verification

- Unit tests cover the phase/progress model and the automatic-close decision for success versus error.
- Existing serial protocol and state archive tests continue to pass.
- Manual check on COM11 verifies that connecting displays the modal, restores the ESP archive, then closes without freezing the window.
