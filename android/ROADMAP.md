# Android parity roadmap

## Milestone 1 - implemented in this slice

- USB Host permission and attach/detach handling for CH343 (`1A86:55D3`).
- PM1 `L`, `T`, `H`, `Q`, and `S` client with bounded reads and strict replies.
- Dark responsive dashboard with connection, runtime, macro, sensitivity, ADS,
  and FOV controls.
- Every write is followed by a fresh state read from the ESP32.

## Milestone 2 - implemented

- Profile library screen driven by `active_weapon`, `profile_order`, and
  `profile_names` received from `L`.
- Capability-filtered per-profile controls (`w_<profile>_<field>`) for sights,
  muzzle attachments, burst, gas compression and extended magazines.
- Runtime profile selection and pause/crouch status from `T`.

## Milestone 3 - implemented

- Android Storage Access Framework picker for `.pmfw` and archive import/export.
- Transactional `W/D/E/G` archive transfer with progress and CRC verification.
- Profile firmware `U/X/Y` transfer with the same bounded chunking rules.

## Compatibility gate

The app must be exercised on at least one Android 6/7 device, one Android 10/11
device, and one Android 13/14/15 device. The cable must enumerate the CH343 as
the USB host's device; charge-only Type-C cables and phones without OTG cannot
be made compatible in software.
