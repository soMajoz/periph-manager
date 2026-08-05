# PMFW migration verification

Date: 2026-08-05  
Worktree: `master` (shared worktree contains pre-existing user/agent edits; no reset or commit performed)

## Source and release hygiene

- `src/sara_engine.rs` is deleted and the desktop runtime/catalog now consume validated PMFW bytes.
- Desktop archive restore ignores legacy `sara_script` fields without writing Lua files.
- Desktop macro import accepts JSON/AMC only; the old Lua/SARA import path and UI are removed.
- The obsolete Arduino `firmware/ESP32S3_Corsair_Recoil` source and Lua-to-PMFW conversion scripts were deleted; `firmware/esp32s3_controller` is the only production ESP32 source.
- Release scan of `target-pmfw-clean/release/periph_manager.exe`:
  - `SARA`, `sara_`, `SaraScriptEngine`, `profile.lua`: absent.
  - `PREVIEW NOTIFICATION`, `PC CLEANER`: absent.
  - `PMFW`, `PROFILE FIRMWARE`, `Kinematic Tremor`: present.

The remaining `lua` match in the executable belongs to the unrelated system-auditor keyword catalogue, not profile loading or runtime execution. Migration tests intentionally retain literal legacy field names to prove that old archives are ignored safely.

## Verification commands

| Area | Command | Result |
| --- | --- | --- |
| Rust | `cargo test --all-targets -- --nocapture` | PASS: 52 unit tests + 26 integration tests |
| Android | `gradlew.bat :app:testDebugUnitTest :app:assembleDebug --no-daemon` (JDK 17) | PASS |
| Android device | `adb install -r ...\\app-debug.apk` and launch `com.periphmanager.android` | PASS on `192.168.1.50:5555` |
| PC release | `cargo build --release --target-dir target-pmfw-clean` | PASS |
| ESP32-S3 | `idf.py build` with ESP-IDF v5.3 | PASS; image 0x64b80 bytes, 61% partition free |
| RP2040 | `cmake --build firmware/rp2040_mouse_bridge/build --parallel 4 --verbose` | PASS; Ninja reports no pending work |

## Produced artifacts

- PC: `target-pmfw-clean/release/periph_manager.exe`
- Android: `android/app/build/outputs/apk/debug/app-debug.apk`
- ESP32-S3: `firmware/esp32s3_controller/build/esp32s3_controller.bin`
- RP2040: `firmware/rp2040_mouse_bridge/build/rp2040_mouse_bridge.uf2`

No firmware was flashed. Build output contains existing ESP-IDF/toolchain informational diagnostics and warnings outside the PMFW runtime; no PMFW compile error remains.
