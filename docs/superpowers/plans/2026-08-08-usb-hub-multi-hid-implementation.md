# USB Hub Multi-HID Bridge Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add one-level USB 2.0 hub support to the ESP32-S3 firmware so one physical mouse and one physical keyboard remain usable concurrently through a dedicated 1 Mbit/s ESP32-S3 → RP2040 HID UART, isolated from the existing PM1/control UART.

**Architecture:** Upgrade the ESP USB stack, keep independent mouse and keyboard HID lifecycles, and publish callbacks into bounded high-priority queues. A portable C keyboard-state core normalizes boot reports, merges physical/generated layers with physical-key priority, and provides stateful RP2040 output; slow persistence and event formatting move off the physical-report task. Keep the original PIO-UART exclusively for PM1/control and route A5/B5 over the user's new hardware-flow-controlled ESP UART2 ↔ RP2040 UART1 link.

**Tech Stack:** ESP-IDF 5.5.5, `espressif/usb_host_hid` 1.2.0, `espressif/usb` 1.5.0, FreeRTOS, Pico SDK/TinyUSB, portable C11 tests through CMake/CTest, existing Rust regression suite.

## Global Constraints

- Preserve both UART links at exactly 1,000,000 baud and preserve packet starts `0xA5` mouse, `0xB5` keyboard, and `0x5A` PM1/control.
- Support exactly one active mouse, one active boot-compatible keyboard, and one external hub level; ignore extra/vendor HID interfaces without disturbing active devices.
- Keep physical HID callbacks non-blocking and free of flash/LittleFS access, UART waits, per-report logs, and PM1 processing.
- Physical release/neutral state outranks movement, hot parameters, PM1, persistence, profiles, and diagnostics.
- Do not add further UARTs, FRAM, unrelated pin changes, VID/PID changes, desktop UI changes, external hub power, commits, or pushes. Use the user's exact wiring: existing PM1/control UART ESP `GPIO17 TX/GPIO18 RX` ↔ RP `GP0 RX/GP1 TX`; dedicated HID UART ESP `GPIO16 TX/GPIO15 RX` ↔ RP `GP5 RX/GP4 TX`, with ESP `GPIO14 RTS` → RP `GP6 CTS` and RP `GP7 RTS` → ESP `GPIO13 CTS`; common GND and 1,000,000 baud on both links. Per the user's later authorization, flashing only the ESP32-S3 via `COM11` is allowed after successful build and software verification; RP2040 flashing remains out of scope.
- Existing mouse descriptor parsing, profiles, Apex/Rust runtime, PM1, and desktop behavior must remain compatible.
- Configuration-only version changes are exempt from TDD; every behavior change must have a focused failing test observed before production code changes.

---

### Task 1: Portable keyboard state model and native behavioral tests

**Files:**
- Create: `firmware/common/hid_keyboard_state.h`
- Create: `firmware/common/hid_keyboard_state.c`
- Create: `firmware/common/CMakeLists.txt`
- Create: `firmware/common/tests/test_hid_keyboard_state.c`

**Interfaces:**
- Produces `pm_hid_keyboard_report_t { uint8_t bytes[8]; }` (the project prefix avoids a collision with TinyUSB's own `hid_keyboard_report_t`).
- Produces `bool hid_keyboard_normalize_boot(const uint8_t *data, size_t length, bool has_report_id, uint8_t report_id, pm_hid_keyboard_report_t *out)`.
- Produces `void hid_keyboard_layers_init(hid_keyboard_layers_t *state)`, `bool hid_keyboard_layers_set_physical(...)`, `bool hid_keyboard_layers_set_generated(...)`, `bool hid_keyboard_layers_clear_physical(...)`, and `bool hid_keyboard_layers_take_merged(...)`.
- Produces `void hid_keyboard_output_init(hid_keyboard_output_state_t *state)`, `bool hid_keyboard_output_set(...)`, `void hid_keyboard_output_force_neutral(...)`, and `bool hid_keyboard_output_take(...)`.

- [ ] **Step 1: Write failing native C tests** for exact 8-byte normalization, verified report-ID stripping, truncated/wrong-ID rejection, modifier OR, de-duplication, physical-first 6KRO ordering, physical rollover propagation, generated overflow truncation, state held while no update exists, duplicate suppression, explicit release, and forced neutral after mount/reset.
- [ ] **Step 2: Run RED** with `cmake -S firmware/common -B target/firmware-common-tests`, `cmake --build target/firmware-common-tests --config Debug`, and `ctest --test-dir target/firmware-common-tests -C Debug --output-on-failure`; expected failure is missing `hid_keyboard_state` declarations/implementation.
- [ ] **Step 3: Implement the minimal C11 state model** with no allocation, locks, platform headers, or hidden global state.
- [ ] **Step 4: Run GREEN** with the same configure/build/CTest commands and require zero failed tests and compiler warnings.
- [ ] **Step 5: Self-review** strict bounds, literal expected fixtures, and mutation cases for wrong ordering, accidental zero, and duplicate reports.

### Task 2: Upgrade the ESP USB stack and enable one-level hubs

**Files:**
- Modify: `firmware/esp32s3_controller/main/idf_component.yml`
- Modify: `firmware/esp32s3_controller/sdkconfig.defaults`
- Regenerate: `firmware/esp32s3_controller/dependencies.lock`
- Modify: `firmware/esp32s3_usb_host_test/main/idf_component.yml`
- Modify: `firmware/esp32s3_usb_host_test/sdkconfig.defaults`
- Regenerate: `firmware/esp32s3_usb_host_test/dependencies.lock`
- Modify: `firmware/esp32s3_usb_host_test/main/main.c`

**Interfaces:**
- Requires ESP-IDF `>=5.5.5,<5.6`, `espressif/usb_host_hid` `1.2.0`, and `espressif/usb` `1.5.0` unless an actual resolver/build error proves that exact trio incompatible.
- Enables `CONFIG_USB_HOST_HUBS_SUPPORTED=y` and disables `CONFIG_USB_HOST_HUB_MULTI_LEVEL` explicitly.

- [ ] **Step 1: Update both manifests and defaults** without hand-editing either lock file and without adding custom hub power-on delay.
- [ ] **Step 2: Resolve dependencies using ESP-IDF Component Manager** and record the exact resolved versions.
- [ ] **Step 3: Update the standalone host diagnostic** to open one mouse and one keyboard independently, ignore vendor/extra interfaces, and log runtime open/start/close errors without `ESP_ERROR_CHECK` resets.
- [ ] **Step 4: Build both ESP projects cleanly** under the selected IDF before integrating production lifecycle code; record any migration compiler errors rather than weakening versions silently.

### Task 3: ESP32 independent mouse/keyboard lifecycle and prioritized report path

**Files:**
- Modify: `firmware/esp32s3_controller/main/CMakeLists.txt`
- Modify: `firmware/esp32s3_controller/main/main.cpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.hpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Test: `firmware/common/tests/test_hid_keyboard_state.c`
- Test: `tests/test_keyboard_packet_contract.rs` only for public wire/status compatibility not covered by native behavior tests.

**Interfaces:**
- Consumes the Task 1 keyboard layer model.
- Keeps one `active_mouse` and one `active_keyboard`, with independent address/interface and counters.
- Publishes `KeyboardEvent { pm_hid_keyboard_report_t report; int64_t received_us; bool disconnect; }` into a bounded queue; disconnect publishes an explicit zero physical state.
- Extends `HostBridgeStatus` by appending keyboard activity/address/interface and diagnostic counters while retaining existing mouse fields and token names.
- Initializes ESP `UART_NUM_2` at 1 Mbit/s on TX GPIO16, RX GPIO15, RTS GPIO14, CTS GPIO13 with hardware CTS/RTS. A5/B5 use only this dedicated HID UART; 5A and all PM1/control traffic remain on existing `UART_NUM_1` GPIO17/GPIO18.

- [ ] **Step 1: Add failing integration-facing tests** that exercise the portable queue/layer decisions and assert the PM1 host-status parser accepts appended keyboard/diagnostic fields without changing existing fields.
- [ ] **Step 2: Run RED** with focused CTest and Cargo test commands and confirm failures are the missing multi-HID behavior.
- [ ] **Step 3: Integrate the common C module** into the ESP component and create a bounded keyboard event queue.
- [ ] **Step 4: Replace the single-device start path** with protocol-based mouse/keyboard selection, graceful open/set-protocol/start cleanup, duplicate rejection, and vendor-interface ignore behavior.
- [ ] **Step 5: Keep callbacks bounded**: copy/decode, timestamp, enqueue, update counters, and return; no UART, persistence, PM1, or per-report log.
- [ ] **Step 6: Drain physical mouse and keyboard before generated work**, update physical/generated keyboard layers on one task, emit B5 only when the merged full state changes, and never gate physical keyboard output on `rp_responses` capacity.
- [ ] **Step 7: Preserve physical keys during Apex generation** by OR-merging modifiers and filling physical keys before generated keys; clear only the physical layer on keyboard disconnect.
- [ ] **Step 8: Move runtime persistence/event flushing** from the physical 1 ms report loop into a separate low-priority task so flash or formatting cannot precede a queued physical report.
- [ ] **Step 9: Guarantee disconnect neutralization** by replacing stale queued state with final keyboard zero and mouse disconnect/zero-button state, then marking only the relevant device inactive.
- [ ] **Step 10: Route A5/B5 over hardware-flow-controlled UART2** without sharing the PM1 UART mutex/queue; keep 5A on UART1 and retain both links at 1 Mbit/s.
- [ ] **Step 11: Run GREEN** for focused CTest/Cargo tests and build the production ESP firmware.

### Task 4: RP2040 stateful keyboard output

**Files:**
- Modify: `firmware/rp2040_mouse_bridge/CMakeLists.txt`
- Modify: `firmware/rp2040_mouse_bridge/src/main.c`
- Test: `firmware/common/tests/test_hid_keyboard_state.c`

**Interfaces:**
- Consumes `hid_keyboard_output_state_t` from Task 1.
- Leaves the 12-byte B5 packet, CRC, sequence byte, MI_02 descriptor, VID/PID, and endpoint unchanged.
- Keeps the existing 1 Mbit/s PIO-UART on RP GP0 RX/GP1 TX for 5A PM1/control.
- Adds RP2040 hardware UART1 at 1 Mbit/s on GP4 TX, GP5 RX, GP6 CTS, GP7 RTS. It receives dedicated A5/B5 from ESP GPIO16 and remains isolated from the control parser/queues.

- [ ] **Step 1: Use the already-failing state-model test** proving an empty queue does not synthesize release and duplicate state does not create output.
- [ ] **Step 2: Add the common C source/include path** to the Pico target.
- [ ] **Step 3: Replace `keyboard_idle_sent` behavior** with the stateful output model: B5 updates remain active until a real update, zero B5, reset, or mount neutralization.
- [ ] **Step 4: On mount/reset request one neutral report; on unmount clear internal state** without creating a post-unmount queue tail.
- [ ] **Step 5: Add the dedicated HID receiver** using RP hardware UART1 with CTS/RTS on GP6/GP7, parse only A5/B5 there, and keep the old PIO-UART servicing 5A without sharing its RX state machine. Retain legacy A5/B5 acceptance on the old stream only if it is required for safe staggered firmware update.
- [ ] **Step 6: Build RP2040 with existing `-Wall -Wextra -Werror`** and rerun native keyboard tests.

### Task 5: Diagnostics, overload behavior, and regression coverage

**Files:**
- Modify: `firmware/esp32s3_controller/main/main.cpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.hpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Modify: `tests/test_controller_event_frames.rs`
- Modify: `tests/test_keyboard_packet_contract.rs`
- Create: `docs/usb-hub-hardware-test.md`

**Interfaces:**
- `USBH STATUS` retains `ready`, `active`, `addr`, `iface`, `buttons`, `events`, and `last`; appended fields expose keyboard active/address/interface, device attach/detach, open/start failures, transfer errors, mouse/keyboard reports, queue drops/high-water, unsupported reports/interfaces, maximum report age, UART sequence/CRC observations available on ESP, and reset reason.

- [ ] **Step 1: Add failing parser/status tests** using a literal expanded `USBH STATUS` line and verify older required fields remain readable.
- [ ] **Step 2: Run RED** and confirm the parser lacks the appended diagnostics rather than failing from fixture mistakes.
- [ ] **Step 3: Add saturating/non-blocking counters** with no per-report log and snapshot them coherently for `H`/host events.
- [ ] **Step 4: Add bounded-queue high-water/drop accounting** and maximum callback-to-dequeue age; final neutral state must supersede backlog on disconnect.
- [ ] **Step 5: Write the hardware test document** covering both attach orders, preconnected boot, individual port switches, held-state disconnect, hub reconnect, 100 cycles, one-hour load, VBUS at each load, 4.75 V minimum, and no external PSU.
- [ ] **Step 6: Run GREEN** for focused tests and all firmware builds.

### Task 6: Whole-project verification and read-only review

**Files:**
- Review all files changed by Tasks 1–5.

- [ ] **Step 1: Run fresh native tests**: configure/build/CTest under `target/firmware-common-tests`.
- [ ] **Step 2: Run fresh Rust suite**: `cargo test --all-targets -- --nocapture`; report pre-existing warnings separately from failures.
- [ ] **Step 3: Run clean ESP builds** for `firmware/esp32s3_controller` and `firmware/esp32s3_usb_host_test` under the exact resolved IDF.
- [ ] **Step 4: Run a clean RP2040 build** with Pico SDK and confirm `-Wall -Wextra -Werror` produces no warnings.
- [ ] **Step 5: Generate one full working-tree diff package** because commits are forbidden, dispatch a read-only final reviewer, and fix every Critical/Important finding through a tested fix loop.
- [ ] **Step 6: Re-read the approved requirements line-by-line**, identify hardware-only acceptance items honestly, then flash only the verified ESP32-S3 image via `COM11` and inspect its boot log. Do not flash RP2040.
