# Permanent XInput Composite Gamepad Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a permanently enumerated Windows Xbox 360 XInput function, controller-owned keyboard/mouse-to-gamepad mappings, and matching full-screen desktop/Android binders without weakening the existing G502 mouse, boot keyboard, PM1, hub recovery, BLE ownership, or physical-input priority.

**Architecture:** The RP2040 exposes the existing three HID functions plus a four-interface Xbox 360 vendor function driven by a TinyUSB application class driver. The ESP32-S3 owns one complete canonical gamepad state, the mapping/tuning archive, capture arbitration, mode transitions, and Apex-generated layer; it sends versioned full-state frames through the dedicated 1 Mbps RTS/CTS UART. Desktop and Android decode the same opaque controller snapshot and the same normalized geometry manifest, but only controller-confirmed events may change their visible mapping state.

**Tech Stack:** RP2040 Pico SDK + TinyUSB C11, ESP-IDF 5.5.5 C++11/FreeRTOS/NVS/LittleFS/cJSON, native C/C++ CMake tests, Rust 2021 + egui 0.28.1, Kotlin 2.0.21 + Android Canvas (API 23-35), PM1 over hidden USB/direct UART/bonded BLE, Cargo/JUnit/Robolectric tests.

## Global Constraints

- Work directly on `master` as requested, but stage and commit only files named by the current task. Before every task run `git status --short` and preserve the pre-existing dirty changes in `firmware/esp32s3_controller/main/{main.cpp,state_protocol.cpp,state_protocol.hpp}` and `tests/test_keyboard_packet_contract.rs`.
- The ESP32-S3 is the only persistent gameplay authority. Desktop and Android may retain modal focus and bonded-device identity, never a second authoritative mapping.
- Keep all user-facing USB functions continuously enumerated: G502-compatible mouse, hidden PM1, boot keyboard, and Xbox 360 XInput. Mouse/Joystick and Rust/Apex switches must not detach USB, change VID/PID, or change the configuration descriptor.
- Preserve `0x046D:0xC08B`, MI_00/MI_01/MI_02 identity, the hidden PM1 usage page/usage, and the existing serial identity. Do not install a third-party Windows gamepad, interception, filter, keyboard-hook, Raw Input, or accessibility driver.
- All new PM1 wire operations are opaque two-letter tokens and numeric/base64 fields. Semantic words are allowed only in internal source identifiers and UI copy.
- Preserve the exact dedicated UART wiring and `1,000,000` baud: ESP GPIO16 TX -> RP GP5 RX, ESP GPIO15 RX <- RP GP4 TX, ESP GPIO14 RTS -> RP GP6 CTS, ESP GPIO13 CTS <- RP GP7 RTS, and GND <-> GND. Do not repurpose the GPIO17/GPIO18 <-> GP0/GP1 control link.
- Physical mouse/keyboard forwarding, safety-neutral edges, and newest gamepad state stay above capture, settings, BLE, console, persistence, and telemetry. No physical HID callback may allocate, format JSON, access flash, wait for transport, or log per report.
- Every queue/mailbox is fixed-size. Regular full gamepad states may supersede an unsent older state; a neutral barrier, release state, or disconnect state may not be superseded before one USB IN report is completed.
- Mouse/keyboard reports are neutral in Joystick mode and forwarded normally in Mouse mode; XInput is neutral in Mouse mode and active in Joystick mode. PM1 remains active in both.
- Use only the selected MIT Gamepad Asset Pack files from audited commit `a6d1113b0b3b2438bbbcb08a33f9a25eb2391d7c`; copy no PadForge source or CC BY-NC-SA assets. Vendor the complete MIT notice and the commercial/platform-art warning.
- The descriptor-only Windows gate in Task 1 is blocking. Do not start Tasks 2-14 until Windows 11 binds the in-box XUSB driver while mouse, keyboard, and PM1 remain usable.
- Do not flash either board before its clean build and automated tests pass. ESP32 flashing uses COM11 only. RP2040 flashing requires the user-visible BOOTSEL mass-storage device and must never overwrite an inferred drive.

---

## File and Responsibility Map

### Portable firmware core

- Create `firmware/common/pm_gamepad_state.h/.c`: canonical Xbox state, exact packed 20-byte XInput report serializer, masks, saturating composition, radial clamp, and neutral predicate.
- Create `firmware/common/pm_gamepad_link.h/.c`: fixed 20-byte ESP->RP frame codec, CRC-16/CCITT, sequence ordering, incremental parser, neutral barrier/latest-state mailbox.
- Create `firmware/common/pm_gamepad_mapping.h/.c`: opaque source/target IDs, fixed 64-entry many-to-many mapping, defaults, validation, SOCD, tuning, binary snapshot codec, and mutation transaction.
- Add focused native tests under `firmware/common/tests/`; register each executable in `firmware/common/CMakeLists.txt`.

### RP2040

- Create `firmware/rp2040_mouse_bridge/src/xinput_descriptors.h/.c`: four Xbox 360 interfaces appended after MI_02, Microsoft OS 1.0 compatible-ID response for interface 3, frozen endpoint allocation.
- Create `firmware/rp2040_mouse_bridge/src/xinput_device.h/.c`: TinyUSB application class driver, bounded OUT drain, neutral/current IN report delivery.
- Create `firmware/rp2040_mouse_bridge/src/xinput_output.h/.c`: latest-state retention, neutral barrier, USB completion retry, and stale-link neutralization.
- Modify `usb_descriptors.{h,c}`, `tusb_config.h`, `tinyusb_api_check.h`, `main.c`, `aux_interfaces.{h,c}`, and `CMakeLists.txt`; delete the obsolete generic HID gamepad queue/report path after XInput is proven.

### ESP32-S3

- Create `firmware/esp32s3_controller/main/gamepad_runtime.hpp/.cpp`: fixed RAM physical state, mapping application, mouse-to-stick conversion, generated layer, atomic mode transition, and TX mailboxes.
- Create `firmware/esp32s3_controller/main/gamepad_store.hpp/.cpp`: A/B NVS mapping records and archive-v3 extraction/injection in exclusive background operations.
- Modify `main.cpp` at `send_keyboard_packet`, `send_mouse_packet`, `process_physical_key_edge`, `process_physical_keyboard_runtime`, and `mouse_uart_task` anchors.
- Modify `state_protocol.{hpp,cpp}` at opaque opcode declarations, `set_hot_param`, input-mode selection, bind capture, event publishing, archive finalize/read, and startup restore anchors.
- Modify `apex_runtime.{hpp,cpp}` to emit a gamepad generated layer in Joystick mode while preserving Mouse-mode behavior.
- Modify ESP component `CMakeLists.txt` to add focused sources and IDF `json` dependency.

### Shared UI assets and geometry

- Create `assets/gamepad/xbox360/` containing the black Xbox 360 base PNG, 17 active-control PNGs, `geometry.json`, `LICENSE.Gamepad-Asset-Pack.txt`, and `ATTRIBUTION.md`.
- Rust loads these with `include_bytes!`/`include_str!`; Android includes the same root directory with `sourceSets["main"].assets.srcDir("../../assets")`. There is no duplicated geometry file.

### Desktop

- Create `src/gamepad_mapping.rs`: opaque IDs, binary snapshot codec, confirmed model, display-label correspondence table.
- Create `src/gamepad_geometry.rs`: normalized geometry parser/validator and viewport transforms.
- Create `src/gamepad_binder.rs`: modal state machine and egui renderer.
- Modify `src/lib.rs`, `src/controller_events.rs`, `src/port_bus.rs`, `src/device_sync.rs`, and `src/main.rs` at `PeriphDashboard`, `BindCaptureTarget`, `update`, and `render_settings_page` anchors.

### Android

- Create `state/GamepadMapping.kt`, `ui/GamepadGeometry.kt`, `ui/GamepadBinderState.kt`, and `ui/GamepadBinderRenderer.kt`.
- Modify `transport/ControllerEvent.kt`, `transport/Pm1Client.kt`, `state/DeviceRepository.kt`, `ui/DashboardView.kt`, `MainActivity.kt`, and `app/build.gradle.kts`.
- Add focused JVM/Robolectric tests under matching `android/app/src/test/...` packages.

---

### Task 1: Descriptor-only permanent XInput prototype and Windows hard gate

**Files:**
- Create: `firmware/rp2040_mouse_bridge/src/xinput_descriptors.h`
- Create: `firmware/rp2040_mouse_bridge/src/xinput_descriptors.c`
- Create: `firmware/rp2040_mouse_bridge/src/xinput_device.h`
- Create: `firmware/rp2040_mouse_bridge/src/xinput_device.c`
- Modify: `firmware/rp2040_mouse_bridge/src/usb_descriptors.h: interface/endpoint enum block`
- Modify: `firmware/rp2040_mouse_bridge/src/usb_descriptors.c: device/configuration/string descriptor callbacks`
- Modify: `firmware/rp2040_mouse_bridge/src/tusb_config.h: class counts and endpoint buffers`
- Modify: `firmware/rp2040_mouse_bridge/src/tinyusb_api_check.h: application-driver callback signatures`
- Modify: `firmware/rp2040_mouse_bridge/src/main.c: main loop and USB callbacks only`
- Modify: `firmware/rp2040_mouse_bridge/CMakeLists.txt: add XInput sources`
- Create: `tests/test_xinput_descriptor_contract.rs`
- Modify: `tests/test_composite_input_contract.rs: replace generic MI_03 assertions`

**Interfaces:**
- Consumes: existing device descriptor `0x046D:0xC08B`, HID interfaces 0/1/2, TinyUSB `usbd_class_driver_t`, GP2040-CE XInput descriptor behavior at commit `d2056cddbf9ea758dfa6dd4687f9855c8f59f74f`.
- Produces: `xinput_device_driver(void) -> usbd_class_driver_t const *`, `xinput_device_send_neutral(void) -> bool`, and a seven-interface composite with XInput control interface 3.

- [ ] **Step 1: Freeze the descriptor contract in a failing executable test**

  Parse the C byte arrays rather than checking only source strings. Require:

  ```rust
  assert_eq!(tree.device_vid_pid(), (0x046d, 0xc08b));
  assert_eq!(tree.interface_numbers(), vec![0, 1, 2, 3, 4, 5, 6]);
  assert_eq!(tree.interface_triplet(3), (0xff, 0x5d, 0x01));
  assert_eq!(tree.interface_triplet(4), (0xff, 0x5d, 0x03));
  assert_eq!(tree.interface_triplet(5), (0xff, 0x5d, 0x02));
  assert_eq!(tree.interface_triplet(6), (0xff, 0xfd, 0x13));
  assert_eq!(tree.endpoint_addresses(), vec![
      0x81, 0x02, 0x82, 0x83,
      0x04, 0x84, 0x05, 0x85, 0x06, 0x86, 0x87,
  ]);
  assert_eq!(tree.xinput_in_packet_size(), 32);
  assert_eq!(tree.xinput_payload_size(), 20);
  assert_eq!(tree.ms_compatible_id(3), b"XUSB10\0\0");
  ```

  Keep existing MI_00 report bytes, MI_01 report bytes, MI_02 boot flags, VID/PID, strings, and hidden usage assertions byte-for-byte.

- [ ] **Step 2: Run the descriptor test and verify the intended failure**

  Run: `cargo test --test test_xinput_descriptor_contract -- --nocapture`

  Expected: FAIL because interface 3 is still a generic HID gamepad and there is no `XUSB10` compatible-ID descriptor.

- [ ] **Step 3: Add the exact Xbox descriptor and custom driver skeleton**

  Append these fixed interfaces/endpoints without changing 0/1/2:

  ```c
  enum {
      ITF_NUM_MOUSE = 0,
      ITF_NUM_VENDOR = 1,
      ITF_NUM_KEYBOARD = 2,
      ITF_NUM_XINPUT_CONTROL = 3,
      ITF_NUM_XINPUT_AUDIO = 4,
      ITF_NUM_XINPUT_PLUGIN = 5,
      ITF_NUM_XINPUT_SECURITY = 6,
      ITF_NUM_TOTAL = 7,
  };

  #define EPNUM_XINPUT_OUT         0x04
  #define EPNUM_XINPUT_IN          0x84
  #define EPNUM_XINPUT_AUDIO_OUT   0x05
  #define EPNUM_XINPUT_AUDIO_IN    0x85
  #define EPNUM_XINPUT_AUX_OUT     0x06
  #define EPNUM_XINPUT_AUX_IN      0x86
  #define EPNUM_XINPUT_PLUGIN_IN   0x87
  ```

  Use the 17-byte control, 27-byte audio, 9-byte plugin, and 6-byte security class descriptors from the audited MIT reference, renumbered as above. Register one application driver:

  ```c
  usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *count) {
      *count = 1;
      return xinput_device_driver();
  }
  ```

  Its `open` callback must claim every declared endpoint, arm only bounded 32-byte OUT buffers, and expose a neutral packed report `{0,20,0,0,0,0,0,0,0,0,{0}}`. OUT completion immediately re-arms the endpoint and stores at most the newest LED/rumble packet; it never waits or logs.

- [ ] **Step 4: Add Microsoft OS 1.0 compatible-ID handling**

  Return string index `0xEE` as `MSFT100` plus vendor code `0x20`. For vendor request `bRequest=0x20`, `wIndex=0x0004`, return a 40-byte Extended Compat ID descriptor with `bFirstInterfaceNumber=3`, compatible ID `XUSB10`, and a zero sub-compatible ID. Reject every other vendor request not owned by the existing firmware.

- [ ] **Step 5: Build and run all descriptor/composite tests**

  Run:

  ```powershell
  cargo test --test test_xinput_descriptor_contract --test test_composite_input_contract
  $env:PICO_SDK_PATH='C:\Users\gagar\.pico-sdk'
  cmake -S firmware/rp2040_mouse_bridge -B firmware/rp2040_mouse_bridge/build -G Ninja
  cmake --build firmware/rp2040_mouse_bridge/build --clean-first --parallel 4
  ```

  Expected: tests PASS; C11 build exits 0 with `-Wall -Wextra -Werror`; `firmware/rp2040_mouse_bridge/build/rp2040_mouse_bridge.uf2` exists.

- [ ] **Step 6: Perform the blocking Windows 11 gate**

  With the user placing the RP2040 in BOOTSEL, resolve exactly one `RPI-RP2` volume, copy the generated UF2, and wait for enumeration. Record `Get-PnpDevice`, `pnputil /enum-devices /connected /class HIDClass`, `pnputil /enum-devices /connected /class XnaComposite`, and a USB descriptor dump under `captures/xinput-descriptor-gate/<timestamp>/`.

  Pass requires all of the following:

  - Windows reports an Xbox 360 controller through the in-box XUSB stack and an XInput tester receives neutral state.
  - G502 mouse movement/buttons, boot keyboard typing/lock LEDs, and PM1 hidden transport remain operational.
  - toggling existing Mouse/Joystick and Rust/Apex settings produces no disconnect sound, device-instance change, or PM1 loss;
  - no third-party INF, filter, or virtual device was installed.

  If any condition fails, stop here, revert only this task's descriptor prototype, and revise the descriptor design. Generic HID gamepad fallback is not an acceptable pass.

- [ ] **Step 7: Commit the gated prototype**

  ```powershell
  git add firmware/rp2040_mouse_bridge/src/xinput_descriptors.h firmware/rp2040_mouse_bridge/src/xinput_descriptors.c firmware/rp2040_mouse_bridge/src/xinput_device.h firmware/rp2040_mouse_bridge/src/xinput_device.c firmware/rp2040_mouse_bridge/src/usb_descriptors.h firmware/rp2040_mouse_bridge/src/usb_descriptors.c firmware/rp2040_mouse_bridge/src/tusb_config.h firmware/rp2040_mouse_bridge/src/tinyusb_api_check.h firmware/rp2040_mouse_bridge/src/main.c firmware/rp2040_mouse_bridge/CMakeLists.txt tests/test_xinput_descriptor_contract.rs tests/test_composite_input_contract.rs
  git commit -m "feat(rp2040): expose permanent xinput function"
  ```

---

### Task 2: Canonical gamepad state and full-state UART codec

**Files:**
- Create: `firmware/common/pm_gamepad_state.h`
- Create: `firmware/common/pm_gamepad_state.c`
- Create: `firmware/common/pm_gamepad_link.h`
- Create: `firmware/common/pm_gamepad_link.c`
- Create: `firmware/common/tests/test_pm_gamepad_state.c`
- Create: `firmware/common/tests/test_pm_gamepad_link.c`
- Modify: `firmware/common/CMakeLists.txt: register two native test executables`

**Interfaces:**
- Consumes: the Task 1 20-byte XInput payload contract.
- Produces: `pm_gamepad_state_t`, `pm_xinput_report_t`, `pm_gamepad_to_xinput`, `pm_gamepad_radial_compose`, `pm_gamepad_frame_encode`, `pm_gamepad_parser_consume`, and `pm_gamepad_mailbox_*` used by both firmwares.

- [ ] **Step 1: Write failing state-layout and math tests**

  Define the exact public types in the test expectations:

  ```c
  typedef struct {
      uint8_t buttons1, buttons2, left_trigger, right_trigger;
      int16_t left_x, left_y, right_x, right_y;
  } pm_gamepad_state_t;

  typedef struct __attribute__((packed)) {
      uint8_t report_id, report_size, buttons1, buttons2;
      uint8_t left_trigger, right_trigger;
      int16_t left_x, left_y, right_x, right_y;
      uint8_t reserved[6];
  } pm_xinput_report_t;
  ```

  Assert `sizeof(pm_xinput_report_t)==20`, little-endian signed axes, exact button masks, neutral serialization, saturating add, and radial clamp for `(32767,32767)` at radii `32767` and `24000`.

- [ ] **Step 2: Write failing frame/parser/mailbox tests**

  Freeze the 20-byte frame:

  ```text
  [0]=D5 [1]=10h [2]=version=1 [3..4]=sequence LE [5]=flags
  [6..17]=complete canonical state [18..19]=CRC16/CCITT-FALSE over [1..17]
  ```

  Require corrupted length/version/CRC rejection, incremental byte recovery, `65535 -> 0` sequence wrap, old/duplicate rejection, regular latest-state replacement, and mandatory neutral delivery before a newer deferred state.

- [ ] **Step 3: Run native tests and verify missing-symbol failures**

  Run:

  ```powershell
  cmake -S firmware/common -B firmware/common/build -G Ninja
  cmake --build firmware/common/build --parallel 4
  ctest --test-dir firmware/common/build --output-on-failure -R "pm_gamepad"
  ```

  Expected: build FAIL because the four new source/header files do not exist.

- [ ] **Step 4: Implement portable C11 state, codec, and mailboxes**

  Use only fixed-width integers. `pm_gamepad_radial_compose(physical_x, physical_y, overlay_x, overlay_y, radial_max, &out_x, &out_y)` adds in 32-bit space and scales with integer `isqrt`; no float and no overflow. `pm_gamepad_mailbox_publish(..., PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER)` occupies a barrier slot until `pm_gamepad_mailbox_mark_sent`; regular states overwrite only the latest slot.

- [ ] **Step 5: Run the full common suite**

  Run: `cmake --build firmware/common/build --parallel 4; ctest --test-dir firmware/common/build --output-on-failure`

  Expected: all existing and new native tests PASS under `/W4 /WX` on Windows.

- [ ] **Step 6: Commit the portable contract**

  ```powershell
  git add firmware/common/pm_gamepad_state.h firmware/common/pm_gamepad_state.c firmware/common/pm_gamepad_link.h firmware/common/pm_gamepad_link.c firmware/common/tests/test_pm_gamepad_state.c firmware/common/tests/test_pm_gamepad_link.c firmware/common/CMakeLists.txt
  git commit -m "feat(firmware): add canonical gamepad link"
  ```

---

### Task 3: RP2040 latest-state XInput output and safety neutral

**Files:**
- Create: `firmware/rp2040_mouse_bridge/src/xinput_output.h`
- Create: `firmware/rp2040_mouse_bridge/src/xinput_output.c`
- Create: `firmware/common/tests/test_xinput_output.c`
- Modify: `firmware/common/CMakeLists.txt: register host test with RP source`
- Modify: `firmware/rp2040_mouse_bridge/src/main.c: HID UART parser, main loop, mount/unmount callbacks`
- Modify: `firmware/rp2040_mouse_bridge/src/xinput_device.{h,c}: current report and completion callback`
- Modify: `firmware/rp2040_mouse_bridge/src/aux_interfaces.{h,c}: remove generic gamepad queue only`
- Modify: `firmware/rp2040_mouse_bridge/CMakeLists.txt: add common codec and xinput_output sources`
- Modify: `tests/test_composite_input_contract.rs: remove generic HID gamepad expectations`

**Interfaces:**
- Consumes: `pm_gamepad_parser_t`, `pm_gamepad_mailbox_t`, `pm_gamepad_to_xinput`, Task 1 `xinput_device_submit(const pm_xinput_report_t *) -> bool`.
- Produces: `xinput_output_init`, `xinput_output_accept`, `xinput_output_take`, `xinput_output_retry`, `xinput_output_service_stale`.

- [ ] **Step 1: Write failing latest/barrier/stale tests**

  Assert: two regular states before a USB poll expose only the second; neutral barrier then pressed state exposes neutral on first poll and pressed on second; rejected USB submission retries unchanged; 100 ms without an accepted frame emits exactly one neutral barrier; mount, unmount, bad CRC, and sequence rollback cannot create a pressed state.

- [ ] **Step 2: Run the focused test and observe the missing implementation**

  Run: `cmake --build firmware/common/build --target test_xinput_output`

  Expected: FAIL because `xinput_output.c` is absent.

- [ ] **Step 3: Implement RP UART parsing and XInput servicing**

  Extend the existing byte parser to recognize `0xD5` alongside `0xA5/0xB5` without changing A5/B5 semantics. On a valid D5 frame call `xinput_output_accept(now_ms, sequence, flags, &state)`. In each main-loop iteration, service TinyUSB first, then UART, then:

  ```c
  xinput_output_service_stale(&xinput_output, to_ms_since_boot(get_absolute_time()), 100u);
  if (xinput_device_ready() && xinput_output_take(&xinput_output, &report)) {
      if (!xinput_device_submit(&report)) xinput_output_retry(&xinput_output);
  }
  ```

  Consume/ignore bounded XInput LED/rumble OUT data. Do not route it into PM1 or keyboard queues.

- [ ] **Step 4: Delete the obsolete generic gamepad path**

  Remove `bridge_queue_gamepad_report`, `bridge_take_gamepad_report`, `gamepad_reports`, `joystick_axis_from_delta`, `send_centered_gamepad_report`, and `TUD_HID_REPORT_DESC_GAMEPAD`. Keep the keyboard latest-state implementation and PM1 rings unchanged.

- [ ] **Step 5: Verify native, Cargo, and RP builds**

  Run:

  ```powershell
  cmake --build firmware/common/build --parallel 4
  ctest --test-dir firmware/common/build --output-on-failure
  cargo test --test test_xinput_descriptor_contract --test test_composite_input_contract --test test_keyboard_packet_contract
  cmake --build firmware/rp2040_mouse_bridge/build --clean-first --parallel 4
  ```

  Expected: all PASS and UF2 regenerated.

- [ ] **Step 6: Commit RP state delivery**

  ```powershell
  git add firmware/rp2040_mouse_bridge firmware/common/tests/test_xinput_output.c firmware/common/CMakeLists.txt tests/test_composite_input_contract.rs
  git commit -m "feat(rp2040): drive xinput from full state frames"
  ```

---

### Task 4: Opaque mapping model, defaults, tuning, and binary snapshot

**Files:**
- Create: `firmware/common/pm_gamepad_mapping.h`
- Create: `firmware/common/pm_gamepad_mapping.c`
- Create: `firmware/common/tests/test_pm_gamepad_mapping.c`
- Modify: `firmware/common/CMakeLists.txt`

**Interfaces:**
- Consumes: `pm_gamepad_state_t` from Task 2 and normalized boot-keyboard/mouse state.
- Produces: fixed IDs/codecs and `pm_gamepad_mapping_apply` used by ESP, Rust, and Kotlin correspondence tables.

- [ ] **Step 1: Freeze opaque IDs and snapshot shape in a failing test**

  Use target IDs `1..26`: A/B/X/Y, LB/RB, LT/RT, Back/Start/Guide, D-pad U/D/L/R, LS/RS click, LS U/D/L/R, RS U/D/L/R, and RS vector. Encode sources as `0x00xx` keyboard usage (including side-specific `E0..E7` modifiers), `0x01xx` mouse button, `0x0201..0x0204` wheel edges, and `0x0301` mouse XY.

  Freeze snapshot payload:

  ```text
  version:u8=1, revision:u32-le, count:u8,
  repeated { target:u8, source:u16-le },
  sensitivity_q8_8:u16, deadzone:u16, curve_q8_8:u16,
  radial_max:u16, flags:u8, reserved:u8
  ```

  Maximum entries are 64; maximum encoded bytes are 208.

- [ ] **Step 2: Add tests for every approved default and many-to-many behavior**

  Assert W/A/S/D -> LS, Mouse XY -> RS vector, LMB/RMB -> RT/LT, Space/Ctrl -> A/B, E/R -> X/Y, Q/Mouse4 -> LB/RB, Shift/MMB -> stick clicks, arrows -> D-pad, Tab/Escape -> Back/Start, and no Guide entry. Assert one source may target two controls and one target may have two sources; exact duplicate pairs are stored once and reported through `duplicate_count` rather than rejected.

- [ ] **Step 3: Add tests for SOCD/tuning/mutation rejection**

  Require neutral opposite-direction resolution, full-scale digital triggers, side-specific modifiers, wheel edge release, finite tuning range conversion, previous-state preservation on malformed snapshot, stale revision, invalid target/source, count overflow, and unsupported version.

- [ ] **Step 4: Run the focused native test and verify RED**

  Run: `cmake --build firmware/common/build --target test_pm_gamepad_mapping`

  Expected: FAIL because `pm_gamepad_mapping.*` does not exist.

- [ ] **Step 5: Implement the fixed mapping transaction API**

  Export exactly:

  ```c
  void pm_gamepad_mapping_defaults(pm_gamepad_mapping_t *out);
  bool pm_gamepad_mapping_validate(const pm_gamepad_mapping_t *mapping,
                                   pm_gamepad_validation_t *result);
  bool pm_gamepad_mapping_mutate(const pm_gamepad_mapping_t *current,
                                 uint32_t expected_revision,
                                 uint8_t operation, uint8_t target,
                                 uint16_t source,
                                 pm_gamepad_mapping_t *next,
                                 pm_gamepad_validation_t *result);
  size_t pm_gamepad_mapping_encode(const pm_gamepad_mapping_t *, uint8_t *, size_t);
  bool pm_gamepad_mapping_decode(const uint8_t *, size_t, pm_gamepad_mapping_t *);
  void pm_gamepad_mapping_apply(const pm_gamepad_mapping_t *,
                                const pm_gamepad_physical_t *,
                                pm_gamepad_state_t *);
  ```

  Mutation operation values are numeric: `0=add`, `1=remove`, `2=clear-target`, `3=reset-defaults`. No wire label is generated by this module.

- [ ] **Step 6: Run the full native suite and commit**

  Run: `cmake --build firmware/common/build --parallel 4; ctest --test-dir firmware/common/build --output-on-failure`

  Then:

  ```powershell
  git add firmware/common/pm_gamepad_mapping.h firmware/common/pm_gamepad_mapping.c firmware/common/tests/test_pm_gamepad_mapping.c firmware/common/CMakeLists.txt
  git commit -m "feat(firmware): add controller mapping model"
  ```

---

### Task 5: ESP real-time routing, atomic mode transition, and TX priority

**Files:**
- Create: `firmware/esp32s3_controller/main/gamepad_runtime.hpp`
- Create: `firmware/esp32s3_controller/main/gamepad_runtime.cpp`
- Create: `firmware/common/tests/test_gamepad_runtime.cpp`
- Modify: `firmware/common/CMakeLists.txt`
- Modify: `firmware/esp32s3_controller/main/main.cpp` at physical keyboard/mouse and `mouse_uart_task` anchors
- Modify: `firmware/esp32s3_controller/main/state_protocol.{hpp,cpp}` at input-mode selection/startup anchors
- Modify: `firmware/esp32s3_controller/main/CMakeLists.txt`
- Modify: `tests/test_keyboard_packet_contract.rs`
- Create: `tests/test_gamepad_realtime_contract.rs`

**Interfaces:**
- Consumes: Task 4 mapping and Task 2 frame mailbox.
- Produces: one real-time authority with `gamepad_runtime_init`, `gamepad_runtime_set_mode`, physical update functions, generated-layer functions, and `gamepad_runtime_take_tx_frame`.

- [ ] **Step 1: Write failing executable mode/routing tests**

  Test the sequence Mouse->Joystick as `neutral mouse`, `neutral keyboard`, `neutral XInput barrier`, then mapped state; Joystick->Mouse as `neutral XInput barrier`, `neutral mouse/keyboard`, then physical mouse/keyboard snapshots. Failure before commit leaves the old mode and output unchanged. Device disconnect clears only that device's sources and emits the required neutral/recomputed state.

- [ ] **Step 2: Write the source contract for the critical path**

  Require the physical path to update fixed RAM and task-notify a dedicated TX task. Forbid `nvs_`, `fopen`, `cJSON`, `protocol_print`, `ESP_LOG`, `vTaskDelay`, and heap allocation inside `gamepad_runtime_on_*`, HID callbacks, and the queue-drain block before physical forwarding.

- [ ] **Step 3: Run tests and verify RED**

  Run: `cmake --build firmware/common/build --target test_gamepad_runtime; cargo test --test test_gamepad_realtime_contract`

  Expected: FAIL with missing runtime API and old `MOUSE_FLAG_JOYSTICK` path.

- [ ] **Step 4: Implement fixed real-time state and mailbox publication**

  `gamepad_runtime_t` contains current mapping, physical keyboard usages, mouse buttons, wheel edges, accumulated mouse vector, generated layer, effective state, active mode, sequence, and `pm_gamepad_mailbox_t`. `gamepad_runtime_set_mode` prepares all three neutral barriers before changing the authoritative enum and returns `false` without mutation if a barrier cannot be reserved.

  A dedicated ESP `gamepad_tx_task` services safety neutral first, then newest regular gamepad state, using the existing flow-controlled HID UART. It writes only complete 20-byte D5 frames. Existing A5/B5 packets retain priority; UART queue pressure may replace only the unsent regular D5 slot.

- [ ] **Step 5: Integrate keyboard and mouse routing without weakening passthrough**

  In Mouse mode keep the existing first-action physical forwarding and call runtime observation afterward. In Joystick mode suppress A5/B5 physical content by sending explicit neutral once at transition, then feed full physical state to `gamepad_runtime`. Capture observation remains after physical state publication.

- [ ] **Step 6: Move input-mode persistence off the command path**

  Replace synchronous `nvs_set_str`/`nvs_commit` inside the `RV` handler with RAM apply + confirmed event + existing low-priority coalesced persistence scheduling. Register an apply callback:

  ```cpp
  using state_protocol_input_mode_apply_fn = bool (*)(bool joystick, void *context);
  void state_protocol_set_input_mode_apply_callback(
      state_protocol_input_mode_apply_fn callback, void *context);
  ```

  Startup restores the saved enum, initializes the runtime once, and emits neutral outputs before any physical state is accepted.

- [ ] **Step 7: Verify native, Cargo, and ESP builds**

  Run:

  ```powershell
  cmake --build firmware/common/build --parallel 4
  ctest --test-dir firmware/common/build --output-on-failure
  cargo test --test test_gamepad_realtime_contract --test test_keyboard_packet_contract --test test_persistence_nonblocking
  cmd /d /c "call C:\Espressif\esp-idf-v5.5.5-clean\export.bat >nul && idf.py -C firmware\esp32s3_controller fullclean build"
  ```

  Expected: all PASS; ESP build exits 0.

- [ ] **Step 8: Commit the runtime**

  Stage only the named new/runtime integration files, including the pre-existing dirty files only after confirming their prior diff is preserved, then commit:

  `git commit -m "feat(esp32): route physical input to xinput"`

---

### Task 6: Joystick-safe Apex generated layer and jitter

**Files:**
- Modify: `firmware/esp32s3_controller/main/apex_runtime.hpp`
- Modify: `firmware/esp32s3_controller/main/apex_runtime.cpp`
- Modify: `firmware/common/tests/test_apex_runtime.cpp`
- Modify: `firmware/esp32s3_controller/main/gamepad_runtime.{hpp,cpp}`
- Modify: `firmware/esp32s3_controller/main/main.cpp` at Apex tick/context-exit anchors
- Modify: `tests/test_apex_runtime_contract.rs`

**Interfaces:**
- Consumes: existing deadline-driven Apex engine and `gamepad_runtime_set_generated_layer`.
- Produces: `ApexGamepadOutput` with a bounded RS overlay and mapped button targets.

- [ ] **Step 1: Add failing executable Joystick jitter tests**

  Add `ApexGamepadOutput { int16_t right_x, right_y; uint32_t target_bits; bool pending; }`. Require LMB+RMB plus enabled jitter, at least one 1 ms USB frame per cyclic phase, physical vector preservation, radial bound, gate-release return to the current physical vector, cancellation on physical override/context exit/disconnect/reset, and no extra mouse report in Joystick mode.

- [ ] **Step 2: Add mapped-action tests**

  Existing generated E/Space/W/Shift actions must resolve through mapping targets while in Joystick mode. Assert every down/release edge remains visible for at least one output frame and ends neutral; Mouse mode retains current keyboard/mouse reports byte-for-byte.

- [ ] **Step 3: Run focused tests and verify behavior is absent**

  Run: `cmake --build firmware/common/build --target test_apex_runtime; ctest --test-dir firmware/common/build -R apex_runtime --output-on-failure`

  Expected: FAIL on missing gamepad-output APIs.

- [ ] **Step 4: Implement deadline-driven gamepad phases**

  Add a mode-specific output adapter to Apex, not a second scheduler. The runtime calculates:

  ```text
  effective_right_stick = radial_clamp(physical_right_stick + jitter_vector)
  ```

  It never teleports outside the radial maximum, never drops physical contribution, never sleeps, and publishes a final physical vector when the gate ends. Armor cursor/click sequence and other Mouse-mode actions remain unchanged.

- [ ] **Step 5: Verify and commit**

  Run the complete common suite, `cargo test --test test_apex_runtime_contract`, and the ESP build from Task 5. Commit named files with `git commit -m "feat(apex): adapt generated output to xinput"`.

---

### Task 7: Controller-owned mapping protocol, capture arbitration, persistence, and archive v3

**Files:**
- Create: `firmware/esp32s3_controller/main/gamepad_store.hpp`
- Create: `firmware/esp32s3_controller/main/gamepad_store.cpp`
- Create: `firmware/common/tests/test_gamepad_store.cpp`
- Modify: `firmware/common/CMakeLists.txt`
- Modify: `firmware/esp32s3_controller/main/state_protocol.{hpp,cpp}` at opcode, capture, event, archive, and startup anchors
- Modify: `firmware/esp32s3_controller/main/main.cpp` at physical keyboard/mouse capture calls
- Modify: `firmware/esp32s3_controller/main/CMakeLists.txt: add gamepad_store.cpp and PRIV_REQUIRES json`
- Create: `tests/test_gamepad_mapping_protocol.rs`
- Modify: `src/device_state.rs: archive v3 field and v1/v2 migration`
- Modify: `android/app/src/main/java/com/periphmanager/android/state/ControllerArchive.kt: archive v3 field and migration`
- Modify: matching Rust/Kotlin archive tests

**Interfaces:**
- Consumes: Task 4 snapshot codec and Task 5 effective mapping apply.
- Produces: opaque PM1 commands/events, one global capture owner, A/B mapping persistence, and archive-v3 import/export.

- [ ] **Step 1: Freeze the opaque wire grammar in failing tests**

  Use exactly:

  ```text
  ZJ                                      request authoritative snapshot
  PM1 ZJ <revision> <crc32> <base64>      snapshot reply
  ZK <expected_rev> <op> <target> <source>
  PM1 ZK <new_revision>                   accepted mutation
  EVENT type=ZL a=<revision> b=<crc32> d=<base64>
  ZD <token> <target>                     target-aware capture start
  ZF                                      owner-route capture cancel
  EVENT type=ZG a=<token> b=<source> c=<target> d=
  ```

  Keep legacy `ZD <token>` behavior for existing Rust/Apex binding fields during migration. Commands contain no readable gamepad/control/source words.

- [ ] **Step 2: Add capture ownership and confirmation tests**

  Test USB/direct UART/BLE competition, global busy response, owner-only cancel, 15-second timeout, route disconnect, reset, full restore, next keyboard edge, mouse button edge, wheel edge, and no Mouse-XY capture from sensor noise. Captured input continues ordinary offline processing. Mapping remains unchanged until `ZK` succeeds; accepted `ZL` broadcasts to every subscribed route.

- [ ] **Step 3: Add A/B persistence and archive tests**

  Require inactive-record write, CRC/schema validation, atomic active-slot flip, previous-record recovery after torn write, defaults when neither record is valid, coalesced background save, and immediate RAM use before flash. Archive v3 contains `gamepad_mapping_b64`; v1/v2 decode to no field and the ESP materializes defaults. On `G`, ESP injects the current confirmed snapshot into the streamed archive; on upload end, it validates the whole JSON plus mapping before either archive slot or mapping slot becomes active.

- [ ] **Step 4: Run focused tests and verify RED**

  Run:

  ```powershell
  cmake --build firmware/common/build --target test_gamepad_store
  cargo test --test test_gamepad_mapping_protocol
  android\gradlew.bat -p android :app:testDebugUnitTest --tests "*ControllerArchiveTest"
  ```

  Expected: FAIL because opcodes, store, and archive-v3 field are missing.

- [ ] **Step 5: Implement transactional store and global capture session**

  `gamepad_store_load` returns the newest valid A/B record; `gamepad_store_schedule` copies one fixed snapshot into a one-deep background mailbox. State protocol owns one `{active,route,token,target,deadline}` capture record protected by its existing protocol lock. Physical callbacks submit numeric sources only and never format the event.

- [ ] **Step 6: Implement validated archive-v3 integration**

  Use IDF cJSON only inside exclusive upload/download/background work. Cap decoded mapping at 208 bytes and reject unknown version, malformed base64, invalid target/source, overflow, stale transaction, or invalid tuning before flipping either active record. HID continues during cJSON/flash work on the lower-priority task; ordinary `ZK` returns the existing opaque busy error while destructive restore owns the route.

- [ ] **Step 7: Verify all firmware/client codec tests and builds**

  Run common CTest, `cargo test --test test_gamepad_mapping_protocol`, Android archive tests, ESP fullclean build, and `git diff --check`. Expected: all PASS.

- [ ] **Step 8: Commit protocol/store/archive changes**

  Commit only named files with `git commit -m "feat(controller): persist opaque gamepad mappings"`.

---

### Task 8: Shared Xbox 360 artwork and canonical geometry

**Files:**
- Create: `assets/gamepad/xbox360/controller_base_black.png`
- Create: `assets/gamepad/xbox360/active/*.png` (A, B, X, Y, Back, Start, Guide, D-pad four directions, LB, RB, LT, RT, LS click, RS click)
- Create: `assets/gamepad/xbox360/geometry.json`
- Create: `assets/gamepad/xbox360/LICENSE.Gamepad-Asset-Pack.txt`
- Create: `assets/gamepad/xbox360/ATTRIBUTION.md`
- Create: `src/gamepad_geometry.rs`
- Create: `tests/test_gamepad_geometry.rs`
- Create: `android/app/src/main/java/com/periphmanager/android/ui/GamepadGeometry.kt`
- Create: `android/app/src/test/java/com/periphmanager/android/ui/GamepadGeometryTest.kt`
- Modify: `src/lib.rs`
- Modify: `Cargo.toml: add image PNG decoder used by egui asset loader`
- Modify: `android/app/build.gradle.kts: include ../../assets as the main asset source`

**Interfaces:**
- Consumes: Task 4 target IDs and audited MIT asset commit.
- Produces: one `GamepadGeometry` target/region/focus model loaded identically by Rust and Android.

- [ ] **Step 1: Vendor the exact licensed art subset**

  Copy the base from `Controller Asset Pack/Xbox 360 Controller Images/Default Theme/Templates/Black/XB360_base_black.png` and the 17 corresponding files from `.../Theme SVG/Theme Assets/Active Presses/`. Rename only destination filenames; do not edit pixels. Copy the upstream MIT license verbatim and record source URL, commit, original paths, and platform-art commercial warning in `ATTRIBUTION.md`.

- [ ] **Step 2: Write failing cross-platform geometry tests**

  Define JSON schema:

  ```json
  {
    "version": 1,
    "art_width": 1545,
    "art_height": 955,
    "focus_order": [7,8,5,6,12,15,14,13,18,19,20,21,16,17,9,10,11,3,4,2,1,22,23,24,25,26],
    "controls": [
      {"target":1,"shape":"ellipse","x":0.769,"y":0.557,"w":0.083,"h":0.111,"layer":"active/a.png"}
    ]
  }
  ```

  Fill all 26 controls with normalized regions measured against the 1545x955 base. Tests require exactly IDs 1..26, no duplicate IDs, every coordinate within 0..1, minimum 32 dp transformed hit size, deterministic focus order, image existence, and matching Rust/Kotlin target sets.

- [ ] **Step 3: Run tests and verify parser/resource failures**

  Run: `cargo test --test test_gamepad_geometry; android\gradlew.bat -p android :app:testDebugUnitTest --tests "*GamepadGeometryTest"`

  Expected: FAIL until both parsers and asset source directory exist.

- [ ] **Step 4: Implement geometry parsers and transforms**

  Rust exports `GamepadGeometry::load_embedded()`, `hit_test(normalized_pos)`, and `fit_into(viewport)`. Kotlin exports the same logical operations from `GamepadGeometry.load(context.assets)`. Sticks return a sub-control menu for four directions/click; right stick includes target 26 for Mouse X/Y. Rendering code receives only transformed rectangles/ellipses and never owns mappings.

- [ ] **Step 5: Verify asset hashes, tests, and Android packaging**

  Run both focused tests plus `android\gradlew.bat -p android :app:assembleDebug`. Inspect APK contents and require exactly one `assets/gamepad/xbox360/geometry.json`.

- [ ] **Step 6: Commit assets and geometry**

  Commit named files with `git commit -m "feat(ui): add shared xbox 360 geometry"`.

---

### Task 9: Desktop opaque protocol and confirmed mapping model

**Files:**
- Create: `src/gamepad_mapping.rs`
- Modify: `src/lib.rs`
- Modify: `src/controller_events.rs` at event enum/parser/opcode constants
- Modify: `src/port_bus.rs` at command classification, session reset, event application, and public methods
- Modify: `src/device_sync.rs` at attach/snapshot/event-gap recovery
- Create: `tests/test_gamepad_mapping_client.rs`
- Modify: `tests/test_controller_event_frames.rs`

**Interfaces:**
- Consumes: Task 7 wire grammar/snapshot and Task 4 ID table.
- Produces: `GamepadMappingSnapshot`, `GamepadMutation`, `MappingConfirmation`, and async controller-confirmed APIs used by the desktop modal.

- [ ] **Step 1: Write failing snapshot/event/revision tests**

  Decode a real 208-byte maximum snapshot; reject bad CRC/base64/version/count. Parse `ZL` into a confirmed snapshot and `ZG` into target-aware capture. Simulate event gap, stale revision, mutation rejection, transport loss, and reconnect. Visible mapping must retain the last confirmed snapshot until a fresh `ZJ` succeeds.

- [ ] **Step 2: Run focused tests and verify RED**

  Run: `cargo test --test test_gamepad_mapping_client --test test_controller_event_frames`

  Expected: FAIL with missing model/events.

- [ ] **Step 3: Implement the correspondence table and codec**

  Keep numeric IDs on transport. `source_label(SourceId)` and `target_label(TargetId)` live only in `gamepad_mapping.rs` and produce keyboard/mouse/controller UI labels. Expose no semantic mapping command string.

- [ ] **Step 4: Add confirmed operations to `BusInterface` and `DeviceSync`**

  Add:

  ```rust
  pub fn gamepad_mapping_snapshot(&mut self) -> Result<GamepadMappingSnapshot, String>;
  pub fn mutate_gamepad_mapping(&mut self, mutation: GamepadMutation) -> Result<u32, String>;
  pub fn begin_gamepad_capture(&mut self, token: u32, target: TargetId) -> Result<(), String>;
  ```

  A mutation stays pending until matching `ZL` revision/snapshot arrives. Event gaps request replay then `ZJ`; no optimistic mapping is committed. Snapshot is cleared on session replacement, not on a transient command timeout while the route remains connected.

- [ ] **Step 5: Verify full Rust tests and commit**

  Run: `cargo test --all-targets`. Expected: all PASS. Commit named files with `git commit -m "feat(pc): add confirmed gamepad mapping client"`.

---

### Task 10: Desktop full-viewport Xbox binder

**Files:**
- Create: `src/gamepad_binder.rs`
- Modify: `src/lib.rs`
- Modify: `src/main.rs` at `PeriphDashboard`, `BindCaptureTarget`, `update`, and `render_settings_page`
- Create: `tests/test_gamepad_binder.rs`
- Modify: `Cargo.toml: add egui test harness compatible with 0.28.1 if not already brought by eframe`

**Interfaces:**
- Consumes: Tasks 8/9 geometry, confirmed snapshot, capture and mutation APIs.
- Produces: `GamepadBinderState` and `render_gamepad_binder(ctx, state, geometry) -> Vec<GamepadBinderAction>`.

- [ ] **Step 1: Write failing pure state-machine tests**

  Cover open/close, target selection, exact layer highlight, add capture, candidate review, remove, clear, reset defaults, duplicate warning, busy/rejected/timeout state, confirmed revision, event-gap refresh, and `Map All` next/skip/back/cancel/finish. Rejection preserves previous confirmed sources and selected target.

- [ ] **Step 2: Write smallest-viewport egui layout tests**

  Render at 800x600 and 1024x640. Assert modal rect equals the available viewport, no child exceeds it, no horizontal scrollbar is created, base art remains centered, panel occupies unused modal space, and every target receives a clickable region of at least 32 logical pixels. Default view has no permanent leader lines.

- [ ] **Step 3: Run focused tests and verify RED**

  Run: `cargo test --test test_gamepad_binder -- --nocapture`

  Expected: FAIL because the modal module is missing.

- [ ] **Step 4: Implement the isolated modal renderer**

  Add one `GAMEPAD BINDINGS` action inside Settings. Render a full-window `egui::Area` over existing content; do not resize the native window. Selecting a control applies the active overlay image/tint and opens a compact panel. Stick selection exposes direction/click sub-controls; right stick also exposes Mouse X/Y. Disable mutation controls until a fresh snapshot is confirmed.

- [ ] **Step 5: Integrate controller-only capture and confirmation**

  Extend `BindCaptureTarget` with `Gamepad(TargetId)` and route only ESP `ZG` candidates. Never read desktop keyboard/mouse events for assignment. Pending rows show a spinner/neutral style, confirmed `ZL` updates styling, and cancel/route loss returns to the selected control.

- [ ] **Step 6: Verify Rust and release build**

  Run: `cargo test --all-targets; cargo build --release`

  Expected: all PASS; existing window dimensions remain unchanged.

- [ ] **Step 7: Commit desktop binder**

  Commit named files with `git commit -m "feat(pc): add xbox mapping modal"`.

---

### Task 11: Android opaque mapping repository and transport parity

**Files:**
- Create: `android/app/src/main/java/com/periphmanager/android/state/GamepadMapping.kt`
- Create: `android/app/src/test/java/com/periphmanager/android/state/GamepadMappingTest.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/transport/ControllerEvent.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/transport/Pm1Client.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/state/DeviceRepository.kt`
- Modify: transport/repository unit tests

**Interfaces:**
- Consumes: the exact Task 7 wire grammar and Task 9 confirmation semantics.
- Produces: `DeviceSnapshot.gamepadMapping`, target-aware capture, mutation methods shared by USB serial and BLE.

- [ ] **Step 1: Port the same binary vectors into failing Kotlin tests**

  Use byte-identical valid/maximum/bad-CRC/bad-version vectors from Rust tests. Parse `ZL` and target-aware `ZG`; assert `sourceLabel`/`targetLabel` tables cover exactly Task 4 IDs.

- [ ] **Step 2: Add repository convergence tests**

  Simulate USB and BLE attach, one-off capture, competing busy, mutation confirmation, rejection, timeout, route loss, sequence gap, replay failure, and fresh snapshot. Assert no optimistic state and no SharedPreferences mapping.

- [ ] **Step 3: Run focused Android tests and verify RED**

  Run: `android\gradlew.bat -p android :app:testDebugUnitTest --tests "*GamepadMappingTest" --tests "*ControllerEventTest"`

  Expected: FAIL with missing model/event fields.

- [ ] **Step 4: Implement transport-independent confirmed state**

  Add `val gamepadMapping: GamepadMappingSnapshot? = null` to `DeviceSnapshot`. `Pm1Client` sends only ZJ/ZK/ZD/ZF; `DeviceRepository` owns pending token/revision and updates snapshot only from matching reply/event. Both existing USB and BLE transports feed the same client code.

- [ ] **Step 5: Verify all Android unit tests and commit**

  Run: `android\gradlew.bat -p android :app:testDebugUnitTest`. Expected: all PASS. Commit named files with `git commit -m "feat(android): add confirmed gamepad mapping state"`.

---

### Task 12: Android full-screen Xbox binder with bottom sheet

**Files:**
- Create: `android/app/src/main/java/com/periphmanager/android/ui/GamepadBinderState.kt`
- Create: `android/app/src/main/java/com/periphmanager/android/ui/GamepadBinderRenderer.kt`
- Create: `android/app/src/test/java/com/periphmanager/android/ui/GamepadBinderStateTest.kt`
- Create: `android/app/src/test/java/com/periphmanager/android/ui/GamepadBinderRenderTest.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/ui/DashboardView.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/MainActivity.kt`
- Modify: `android/app/build.gradle.kts: Robolectric test dependency and include Android resources in unit tests`

**Interfaces:**
- Consumes: Tasks 8/11 shared assets, geometry, snapshot, and repository operations.
- Produces: an in-app full-screen modal with bottom sheet and the same logical target/focus/Map-All behavior as desktop.

- [ ] **Step 1: Port the desktop binder state scenarios into Kotlin tests**

  Test target selection, stick sub-controls, add/remove/clear/reset, duplicate warning, candidate/confirmation, rejection/timeout, and deterministic Map All. Compare the full focus-order array with `geometry.json`.

- [ ] **Step 2: Add Robolectric screenshots at supported minimum sizes**

  Render modal bitmaps at 360x640 and 412x732. Assert base art is fully inside the viewport, no target region leaves bounds, all hit regions meet 32 dp, bottom sheet does not change `DashboardView` measured height, and the default image contains no leader-line layer. Store the two deterministic PNG goldens under `android/app/src/test/resources/gamepad/`.

- [ ] **Step 3: Run focused tests and verify RED**

  Run: `android\gradlew.bat -p android :app:testDebugUnitTest --tests "*GamepadBinder*"`

  Expected: FAIL because renderer/state do not exist.

- [ ] **Step 4: Implement modal drawing and touch routing**

  Add `OpenGamepadBinder` to Settings. While open, `DashboardView.onDraw` delegates the whole viewport to `GamepadBinderRenderer`; outer ScrollView content and measured height remain unchanged. Render the shared base bitmap, exact selected overlay/tint, and bottom sheet. `onTouchEvent` hit-tests geometry first and bottom-sheet controls second.

- [ ] **Step 5: Route actions through `MainActivity` and repository only**

  `MainActivity` starts/cancels controller capture, sends mutation, and leaves the candidate/pending state visible until `DeviceSnapshot.gamepadMapping.revision` advances. It never invokes Android key/accessibility listeners.

- [ ] **Step 6: Verify Android tests, lint, and APK**

  Run:

  ```powershell
  android\gradlew.bat -p android :app:testDebugUnitTest :app:lintDebug :app:assembleDebug
  ```

  Expected: all tasks PASS and APK contains the shared assets once.

- [ ] **Step 7: Commit Android binder**

  Commit named files with `git commit -m "feat(android): add xbox mapping modal"`.

---

### Task 13: Cross-stack integration, stale/release stress, and cleanup

**Files:**
- Create: `tests/test_xinput_integration.rs`
- Modify: `tests/test_e2e_stress.rs`
- Modify: `tests/test_composite_e2e.rs`
- Modify: `tests/test_system_hygiene.rs`
- Modify: any files from Tasks 1-12 only when an executable regression exposes a defect
- Delete: obsolete generic gamepad constants/tests/helpers and any unused experimental binder assets
- Create: `docs/superpowers/reports/2026-08-11-xinput-composite-gamepad-verification.md`

**Interfaces:**
- Consumes: the complete implementation.
- Produces: one verified release candidate and an evidence report; no new runtime API.

- [ ] **Step 1: Add an executable two-chip transport simulation**

  Feed physical keyboard/mouse sequences into the ESP-side portable runtime, encode D5, inject corruption/reordering/pressure, decode in the RP output state, and assert the exact XInput report stream. Cover mapping changes during holds, mode switches, device disconnect, ESP reset, RP reset, sequence wrap, stale 100 ms, neutral barrier, and simultaneous A5/B5/PM1 traffic.

- [ ] **Step 2: Add a one-hour-equivalent deterministic stress test**

  Simulate 3,600,000 1 ms ticks with 1000 Hz mouse state, keyboard chords, jitter, captures, ZK mutations, BLE/direct events, console traffic, XInput OUT, and periodic disconnects. Require zero stuck controls, zero lost neutral barriers, bounded mailbox depth, no mapping revision regression, and final all-neutral state.

- [ ] **Step 3: Run the complete clean verification matrix**

  Run:

  ```powershell
  cmake --build firmware/common/build --clean-first --parallel 4
  ctest --test-dir firmware/common/build --output-on-failure
  cargo test --all-targets
  cargo build --release
  cmake --build firmware/rp2040_mouse_bridge/build --clean-first --parallel 4
  cmd /d /c "call C:\Espressif\esp-idf-v5.5.5-clean\export.bat >nul && idf.py -C firmware\esp32s3_controller fullclean build"
  android\gradlew.bat -p android clean :app:testDebugUnitTest :app:lintDebug :app:assembleDebug
  git diff --check
  ```

  Expected: every command exits 0. Record test counts, binary/UF2/APK paths, sizes, and SHA-256 hashes.

- [ ] **Step 4: Remove superseded code and prove it is absent**

  Require these scans to return no active implementation matches: `TUD_HID_REPORT_DESC_GAMEPAD`, `CFG_TUD_HID_EP_BUFSIZE_GAMEPAD`, `bridge_queue_gamepad_report`, `joystick_axis_from_delta`, generic `ITF_NUM_GAMEPAD`, local Android mapping preferences, desktop OS key capture, PadForge assets/code, and unused mock controller artwork. Rerun the full matrix after deletion.

- [ ] **Step 5: Commit the verified integration**

  Commit tests, cleanup, and report with `git commit -m "test: verify permanent xinput composite"`.

---

### Task 14: Real-hardware acceptance on the production setup

**Files:**
- Modify: `docs/superpowers/reports/2026-08-11-xinput-composite-gamepad-verification.md` with measured results only

**Interfaces:**
- Consumes: verified ESP binary, RP UF2, desktop release binary, Android debug APK, powered hub, Corsair Sabre Pro, Bloody Naraka Bladepoint Edition, COM11.
- Produces: final release decision grounded in hardware evidence.

- [ ] **Step 1: Flash verified artifacts safely**

  Flash ESP32 only after COM11 identity is confirmed:

  ```powershell
  cmd /d /c "call C:\Espressif\esp-idf-v5.5.5-clean\export.bat >nul && idf.py -C firmware\esp32s3_controller -p COM11 flash"
  ```

  Flash RP only after the user enters BOOTSEL and exactly one resolved volume has label `RPI-RP2`; copy the verified UF2 to that explicit volume. Record hashes before and after.

- [ ] **Step 2: Repeat the descriptor gate with production firmware**

  Confirm one stable device instance with G502 mouse, boot keyboard, PM1, and Xbox 360 controller. Repeated Mouse/Joystick and Rust/Apex changes cause no Windows USB sound, re-enumeration, or PM1 loss.

- [ ] **Step 3: Exercise every control and binding source**

  Through the powered hub use the Corsair/Bloody pair to test A/B/X/Y, bumpers, triggers, Back/Start/Guide, D-pad, stick clicks, both stick directions, Mouse X/Y, every supported mouse button, all wheel directions, modifiers, duplicate mappings, and one source driving multiple targets. Repeat assignment from desktop USB/direct route and Android BLE.

- [ ] **Step 4: Exercise safety and restoration**

  Reboot both chips, disconnect each physical device while holding a mapped input, break the dedicated UART temporarily, cancel capture, lose BLE, create an event gap, and import a valid/invalid v3 archive. Every failure ends neutral or preserves the previous confirmed mapping; reconnect requests a fresh snapshot.

- [ ] **Step 5: Run the physical one-hour soak**

  Hold 1000 Hz mouse traffic plus keyboard input while changing hot settings, bindings, context/mode, console filters, and BLE/desktop control. Exercise XInput LED/rumble OUT and Apex jitter with continuous physical aiming. Pass requires zero stuck controls, input freezes, resets, event gaps, USB reconnects, or unconfirmed UI states.

- [ ] **Step 6: Record the release decision**

  Mark every hardware row PASS/FAIL with timestamp and observation. The feature is complete only if all descriptor, automated, build, desktop, Android, restoration, jitter, and one-hour soak rows pass. Commit the measured report with `git commit -m "docs: record xinput hardware acceptance"`.

---

## Plan Self-Review Record

- **Spec coverage:** Tasks 1/3 cover permanent XInput and Windows binding; Tasks 2/5 cover full-state UART, priority, stale neutral, and mode transitions; Tasks 4/7 cover many-to-many mappings, tuning, opaque capture, confirmation, controller authority, persistence, archive import, and event recovery; Task 6 covers Joystick jitter/Apex; Tasks 8/10/12 cover licensed artwork, one geometry, full-screen desktop/Android binders, stick sub-controls, and Map All; Tasks 13/14 cover cleanup, all builds, and production hardware acceptance.
- **Placeholder scan:** The plan contains no deferred implementation markers or unspecified error-handling steps. Every task names concrete files, interfaces, test commands, expected RED/GREEN result, and commit boundary.
- **Type consistency:** `pm_gamepad_state_t`, `pm_xinput_report_t`, 20-byte D5 frame, 64-entry/208-byte mapping snapshot, target IDs 1..26, source-ID ranges, ZJ/ZK/ZL/ZD/ZF/ZG grammar, `GamepadMappingSnapshot`, and geometry target set are defined once and consumed with the same names and sizes throughout later tasks.
