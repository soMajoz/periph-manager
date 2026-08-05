# Peripheral Manager Android

This is a separate Android controller for the same ESP32 state protocol used by
the desktop application. The ESP32 remains the source of truth: the app reads
`L`, `T`, `H`, and `Q` after every connection and sends individual `S key value`
updates instead of maintaining an authoritative local settings database.

## USB connection

The phone must support USB Host/OTG and be the host side of a data-capable
Type-C to Type-C cable. The ESP32 side is connected through the CH343 UART
bridge (`VID 0x1A86`, `PID 0x55D3`). Android permission is requested only for
that attached USB device. The transport is 115200 8-N-1 to match the direct
ESP32 COM path in the desktop client.

The app uses the MIT-licensed `usb-serial-for-android` driver stack. It prefers
the standard CDC/ACM probe (the tested CH343 descriptor is CDC) and keeps an
explicit CH343/CH34x fallback for vendor-specific board revisions.

Once connected, the repository refreshes the chip snapshot every 1.5 seconds
and immediately after each write. The UI never applies an optimistic local
setting: a slider/button update is shown only after the ESP32 returns the new
`L`/`T` state.

## Mobile feature parity

The three adaptive pages mirror the current controller workflow: CONTROL
exposes profile selection, capability-filtered per-profile sight/muzzle
choices, burst/gas/extended-mag modules, global toggles, bindings and
tuning; PRESETS saves/applies convenience values locally; PROFILE FW validates,
uploads and downloads the desktop-compatible
`.pmfw` binary. Device archives use the PM1 `G/W/D/E` protocol with CRC32 and
180-byte base64 chunks. Local presets are convenience
data only—the live ESP32 state is always re-read after a write.

The PM1 parameter reader also resynchronizes on `PM1 PARAMS <count>` and
consumes through `PM1 PARAMS END`, which keeps the client compatible with
older controller builds that report stale legacy NVS keys in the count.
The command reader also discards ANSI-coloured ESP-IDF diagnostic lines that
can be interleaved on the shared CH343 stream, so a profile-switch log cannot
be mistaken for a failed `PM1 PARAM_OK` acknowledgement.

Sensitivity, ADS sensitivity, FOV and motion-smoothing strength are edited
through a numeric keyboard; the Android client validates the same ranges as
desktop before sending `S`. Bindings use a searchable canonical keyboard/mouse
catalogue (including the full HID mouse range) and fuzzy normalization, so
`left control` resolves to `Left Ctrl`. The ESP32 reports the number of buttons
learned from the connected mouse HID descriptor; the selector narrows its
mouse list to that count when the firmware supports the field. After
`PM1 PARAM_OK`, the changed value is rendered immediately; the remaining
device snapshot is reconciled in a short background refresh.

For the built-in Rust profiles, the app applies the validated 16-profile
compatibility table before reading legacy PMFW capability bits. This prevents an
old package from exposing universal modifiers on weapons that cannot accept
them. Custom PMFW profiles still use their packaged capabilities. Unsupported
legacy identifiers are filtered before they reach the profile picker. A profile with
no compatible sight therefore has no Sight row at all; it is not presented as
a selector containing only `None`.

## Build

The local Windows toolchain is installed per-user: Microsoft OpenJDK 17,
Android SDK Platform 35, Build Tools 34/35, Platform Tools (`adb`) and Gradle
8.9. The project includes a Gradle wrapper, so from this directory run:

```powershell
.\gradlew.bat :app:assembleDebug
```

The debug APK is written to
`app/build/outputs/apk/debug/app-debug.apk`. With a USB-debuggable Android
device connected, install it using:

```powershell
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

Android Studio remains optional; the command-line toolchain is sufficient for
builds and device deployment.
