# BLE Owner Transport Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a one-owner Android BLE control transport to the ESP32-S3 while preserving controller authority and guaranteeing that physical Corsair/Bloody USB HID traffic remains higher priority.

**Architecture:** ESP-IDF NimBLE exposes one custom GATT byte stream and feeds a third `StateProtocolRoute`; pairing, ownership, and buffering stay behind small testable modules. Android implements the existing `Pm1Duplex` interface over `BluetoothGatt`, so `Pm1Client`, `DeviceRepository`, and controller-owned state remain shared with USB. NimBLE host allocations use the board's 8 MB octal PSRAM, and BLE yields to USB root recovery.

**Tech Stack:** ESP-IDF 5.5.5, NimBLE peripheral/GATT server, FreeRTOS, NVS, native C11/C++11 CMake tests, Kotlin/JVM 17, Android API 23-35 BluetoothGatt, Gradle unit tests, Rust regression tests.

## Global Constraints

- Use ESP-IDF `>=5.5.5,<5.6`; keep `espressif/usb_host_hid` at `1.2.0` and `espressif/usb` at `1.5.0`.
- The ESP32-S3 is the only source of truth; Android and PC never persist controller settings as authority.
- Physical HID callbacks never call NimBLE, wait for BLE, or allocate BLE messages.
- BLE supports exactly one connection and one bonded owner.
- Fixed UUIDs: service `6f5d9c72-3a41-4e8b-91c6-7b20d4f1a8e3`, RX `a16c2e53-7d40-49bf-8e12-35f9c0ab7461`, TX `c84b710d-5e62-43a9-b7f0-91d326ac58e4`.
- The BLE-only owner-reset opcode is `YW`; no human-readable BLE command names are added to the wire.
- Runtime `BOOT`: 2 seconds opens pairing only when unowned; 5 seconds clears only the BLE owner and opens a 60-second pairing window.
- PC and BLE hot commands serialize in arrival order; archive/profile-firmware transfers keep one route owner and commit atomically.
- Hot-command targets are p95 <= 50 ms and p99 <= 100 ms.
- Superseded Wi-Fi code and permissions are deleted; transport-neutral `Pm1Duplex` remains.
- Preserve unrelated dirty-worktree changes. Every commit stages only paths named by its task.

---

## File map

New firmware-neutral units:

- `firmware/common/ble_pairing_state.{h,c}` — button timing and pairing-window state.
- `firmware/common/ble_owner_record.{h,c}` — versioned/checksummed owner identity.
- `firmware/common/ble_stream_core.{h,c}` — bounded RX line assembly and reply/event TX queues.
- `firmware/common/ble_lifecycle_state.{h,c}` — USB-stability-to-radio action policy.
- `firmware/common/ble_access_policy.{h,c}` — encrypted owner/pairing-candidate authorization.
- `firmware/common/protocol_transaction_owner.{h,c}` — route ownership for long transactions.

New ESP-specific units:

- `firmware/esp32s3_controller/main/ble_ids.hpp` — fixed UUIDs and opaque reset opcode.
- `firmware/esp32s3_controller/main/ble_owner_store.{hpp,cpp}` — separate `pm1_ble` NVS namespace and bond deletion.
- `firmware/esp32s3_controller/main/ble_transport.{hpp,cpp}` — NimBLE lifecycle, GATT access, owner enforcement, PM1 bridge, queues, diagnostics.

New Android units:

- `android/app/src/main/java/com/periphmanager/android/transport/BleIds.kt`.
- `android/app/src/main/java/com/periphmanager/android/transport/BleStreamBuffer.kt`.
- `android/app/src/main/java/com/periphmanager/android/transport/BleGattSession.kt`.
- `android/app/src/main/java/com/periphmanager/android/transport/BlePm1Duplex.kt`.
- `android/app/src/main/java/com/periphmanager/android/transport/AndroidBleGattSession.kt`.
- `android/app/src/main/java/com/periphmanager/android/transport/BlePm1Transport.kt`.
- `android/app/src/main/java/com/periphmanager/android/BleConnectionStore.kt`.

Delete after BLE replacement is connected:

- `android/app/src/main/java/com/periphmanager/android/ConnectionStore.kt`.
- `android/app/src/main/java/com/periphmanager/android/transport/WifiPm1Transport.kt`.
- `android/app/src/main/java/com/periphmanager/android/transport/WifiSocketDuplex.kt`.

---

### Task 1: Pairing state and owner-record core

**Files:**
- Create: `firmware/common/ble_pairing_state.h`
- Create: `firmware/common/ble_pairing_state.c`
- Create: `firmware/common/ble_owner_record.h`
- Create: `firmware/common/ble_owner_record.c`
- Create: `firmware/common/tests/test_ble_pairing_state.c`
- Create: `firmware/common/tests/test_ble_owner_record.c`
- Modify: `firmware/common/CMakeLists.txt`

**Interfaces:**
- Produces: `pm_ble_pairing_init`, `pm_ble_pairing_poll`, `pm_ble_pairing_window_open`, `pm_ble_owner_record_make`, `pm_ble_owner_record_valid`, `pm_ble_owner_record_matches`.
- Consumes: monotonic uint32 milliseconds and a logical button sample; no ESP-IDF dependency.

- [ ] **Step 1: Write failing pairing tests**

```c
static void unowned_two_second_hold_opens_for_sixty_seconds(void) {
    pm_ble_pairing_state_t s;
    pm_ble_pairing_init(&s, false, 1000u);
    assert(pm_ble_pairing_poll(&s, true, false, 1000u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&s, true, false, 2999u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&s, true, false, 3000u) == PM_BLE_PAIRING_OPEN_WINDOW);
    assert(pm_ble_pairing_window_open(&s, 62999u));
    assert(!pm_ble_pairing_window_open(&s, 63000u));
}

static void owned_five_second_hold_resets_only_owner(void) {
    pm_ble_pairing_state_t s;
    pm_ble_pairing_init(&s, true, 0u);
    assert(pm_ble_pairing_poll(&s, true, true, 2000u) == PM_BLE_PAIRING_NONE);
    assert(pm_ble_pairing_poll(&s, true, true, 5000u) ==
           PM_BLE_PAIRING_RESET_OWNER_AND_OPEN);
}
```

Add literal cases for release/repress, no repeated action while held, window expiry, owner creation during a window, and `UINT32_MAX` wraparound. Owner-record tests make one record, mutate every field independently, and require validation/matching to fail.

- [ ] **Step 2: Run the native target and observe RED**

```powershell
cmd /d /c "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat\" >nul && cmake -S firmware\common -B firmware\common\build-native-msvc-ble -G \"NMake Makefiles\" && cmake --build firmware\common\build-native-msvc-ble"
```

Expected: compile failure because the BLE headers/functions do not exist.

- [ ] **Step 3: Implement the minimal public types**

```c
typedef enum {
    PM_BLE_PAIRING_NONE = 0,
    PM_BLE_PAIRING_OPEN_WINDOW = 1,
    PM_BLE_PAIRING_RESET_OWNER_AND_OPEN = 2,
} pm_ble_pairing_action_t;

typedef struct {
    uint32_t pressed_since_ms;
    uint32_t window_deadline_ms;
    bool tracking_press;
    bool short_action_fired;
    bool reset_action_fired;
} pm_ble_pairing_state_t;

typedef struct {
    uint8_t version;
    uint8_t address_type;
    uint8_t identity_address[6];
    uint32_t checksum;
} pm_ble_owner_record_t;
```

Use elapsed subtraction `(uint32_t)(now - then)` for holds and `(int32_t)(now - deadline) < 0` for the window. Compute CRC-32/ISO-HDLC over the first eight record bytes and require `version == 1`.

- [ ] **Step 4: Run all native common tests**

```powershell
cmd /d /c "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat\" >nul && cmake --build firmware\common\build-native-msvc-ble && ctest --test-dir firmware\common\build-native-msvc-ble --output-on-failure"
```

Expected: all existing and new targets pass with `/W4 /WX`.

- [ ] **Step 5: Commit Task 1**

```powershell
git add firmware/common/ble_pairing_state.* firmware/common/ble_owner_record.* firmware/common/tests/test_ble_pairing_state.c firmware/common/tests/test_ble_owner_record.c firmware/common/CMakeLists.txt
git commit -m "feat(firmware): define BLE owner pairing state"
```

---

### Task 2: Bounded BLE stream and priority queues

**Files:**
- Create: `firmware/common/ble_stream_core.h`
- Create: `firmware/common/ble_stream_core.c`
- Create: `firmware/common/tests/test_ble_stream_core.c`
- Modify: `firmware/common/CMakeLists.txt`

**Interfaces:**
- Produces: `pm_ble_rx_init`, `pm_ble_rx_push`, `pm_ble_tx_init`, `pm_ble_tx_enqueue`, `pm_ble_tx_take`.
- Consumes: caller-owned fixed buffers; RX capacity is exactly 384 bytes to match controller PM1 command capacity.

- [ ] **Step 1: Write failing real-buffer tests**

```c
static void arbitrary_fragments_emit_exact_lines(void) {
    pm_ble_rx_state_t rx;
    pm_ble_rx_init(&rx);
    assert(pm_ble_rx_push(&rx, (const uint8_t *)"Sfoo=", 5, collect_line, NULL) == PM_BLE_RX_OK);
    assert(pm_ble_rx_push(&rx, (const uint8_t *)"1\nP\n", 4, collect_line, NULL) == PM_BLE_RX_OK);
    assert(collected_count == 2);
    assert(strcmp(collected[0], "Sfoo=1") == 0);
    assert(strcmp(collected[1], "P") == 0);
}

static void replies_preempt_events_without_corruption(void) {
    uint8_t reply_storage[32], event_storage[32], out[8];
    pm_ble_tx_state_t tx;
    pm_ble_tx_init(&tx, reply_storage, sizeof reply_storage, event_storage, sizeof event_storage);
    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_EVENT, (const uint8_t *)"event", 5));
    assert(pm_ble_tx_enqueue(&tx, PM_BLE_TX_REPLY, (const uint8_t *)"ok", 2));
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 2 && memcmp(out, "ok", 2) == 0);
    assert(pm_ble_tx_take(&tx, out, sizeof out) == 5 && memcmp(out, "event", 5) == 0);
}
```

Add CRLF, empty line, 383-byte payload, oversize reset, queue wrap, atomic enqueue failure, partial take, and disconnect reset cases.

- [ ] **Step 2: Run and observe RED**

```powershell
cmake --build firmware/common/build-native-msvc-ble --target test_ble_stream_core
```

Expected: target/source absent.

- [ ] **Step 3: Implement fixed-storage rings**

```c
typedef enum { PM_BLE_TX_REPLY = 0, PM_BLE_TX_EVENT = 1 } pm_ble_tx_class_t;
typedef enum { PM_BLE_RX_OK = 0, PM_BLE_RX_LINE_TOO_LONG = 1 } pm_ble_rx_result_t;
typedef void (*pm_ble_line_callback_t)(const uint8_t *, size_t, void *);

bool pm_ble_tx_enqueue(pm_ble_tx_state_t *, pm_ble_tx_class_t,
                       const uint8_t *, size_t);
size_t pm_ble_tx_take(pm_ble_tx_state_t *, uint8_t *, size_t);
```

Store complete enqueue records with a two-byte length prefix so failure cannot expose a partial reply. Drain replies before events. Do not allocate inside these functions.

- [ ] **Step 4: Run the complete native suite**

```powershell
cmake --build firmware/common/build-native-msvc-ble
ctest --test-dir firmware/common/build-native-msvc-ble --output-on-failure
```

Expected: all tests pass.

- [ ] **Step 5: Commit Task 2**

```powershell
git add firmware/common/ble_stream_core.* firmware/common/tests/test_ble_stream_core.c firmware/common/CMakeLists.txt
git commit -m "feat(firmware): add bounded BLE stream queues"
```

---

### Task 3: BLE protocol route and long-transaction ownership

**Files:**
- Create: `firmware/common/protocol_transaction_owner.h`
- Create: `firmware/common/protocol_transaction_owner.c`
- Create: `firmware/common/tests/test_protocol_transaction_owner.c`
- Modify: `firmware/common/CMakeLists.txt`
- Modify: `firmware/esp32s3_controller/main/state_protocol.hpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Modify: `firmware/esp32s3_controller/main/CMakeLists.txt`

**Interfaces:**
- Produces: `StateProtocolRoute::Ble`, `pm_transaction_try_acquire`, `pm_transaction_owned_by`, `pm_transaction_release_if_owner`.
- Consumes: route IDs `0..STATE_PROTOCOL_ROUTE_COUNT-1`; archive and firmware each own an independent state.

- [ ] **Step 1: Write failing ownership tests**

```c
static void one_route_owns_until_commit_or_disconnect(void) {
    pm_transaction_owner_t owner = PM_TRANSACTION_OWNER_INIT;
    assert(pm_transaction_try_acquire(&owner, 2));
    assert(pm_transaction_owned_by(&owner, 2));
    assert(!pm_transaction_try_acquire(&owner, 1));
    assert(!pm_transaction_release_if_owner(&owner, 1));
    assert(pm_transaction_release_if_owner(&owner, 2));
    assert(pm_transaction_try_acquire(&owner, 1));
}
```

Add independent archive/firmware owners and invalid-route cases.

- [ ] **Step 2: Run and observe RED**

```powershell
cmake --build firmware/common/build-native-msvc-ble --target test_protocol_transaction_owner
```

Expected: target/source absent.

- [ ] **Step 3: Implement arbiter and third route**

```cpp
enum class StateProtocolRoute : uint8_t {
    Rp2040,
    DirectUart,
    Ble,
    Count,
};
```

Replace duplicated owner comparisons with the helper. `state_protocol_reset_route(Ble)` and `state_protocol_cancel_route(Ble)` cancel only BLE-owned staging, subscriptions, captures, and in-flight cursors. Keep all route loops bounded by `STATE_PROTOCOL_ROUTE_COUNT`.

- [ ] **Step 4: Run native, Rust, and ESP builds**

```powershell
ctest --test-dir firmware/common/build-native-msvc-ble --output-on-failure
cargo test --test test_edge_event_routing --test test_protocol_serialization --test test_radio_usb_memory_contract
```

From `firmware/esp32s3_controller`:

```powershell
cmd /d /c "call C:\Espressif\esp-idf-v5.5.5-clean\export.bat >nul && idf.py build"
```

Expected: all pass and no route storage is fixed to two.

- [ ] **Step 5: Commit Task 3**

```powershell
git add firmware/common/protocol_transaction_owner.* firmware/common/tests/test_protocol_transaction_owner.c firmware/common/CMakeLists.txt firmware/esp32s3_controller/main/state_protocol.* firmware/esp32s3_controller/main/CMakeLists.txt
git commit -m "feat(protocol): add isolated BLE route ownership"
```

---

### Task 4: Enable and verify external PSRAM

**Files:**
- Modify: `firmware/esp32s3_controller/sdkconfig.defaults`
- Modify generated: `firmware/esp32s3_controller/sdkconfig`
- Modify: `firmware/esp32s3_controller/main/main.cpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.hpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Modify: `android/app/src/main/java/com/periphmanager/android/transport/ControllerEvent.kt`
- Modify: `android/app/src/test/java/com/periphmanager/android/transport/ControllerEventTest.kt`
- Modify: `tests/test_controller_event_frames.rs`

**Interfaces:**
- Produces host fields `heap_int`, `heap_int_largest`, `heap_dma`, `heap_ext`.
- Consumes the N16R8 board's 8 MB octal PSRAM at 80 MHz.

- [ ] **Step 1: Add failing literal parser fixtures**

```kotlin
val status = ControllerEventParser.parse(
    "PM1 EVENT boot=4 seq=9 type=host ready=1 active=1 addr=2 iface=1 " +
        "buttons=8 events=41 heap_int=120000 heap_int_largest=64000 " +
        "heap_dma=98000 heap_ext=8380000"
) as HostEvent
assertEquals(120000L, status.internalHeapBytes)
assertEquals(8_380_000L, status.externalHeapBytes)
```

The Rust fixture requires the same four numeric keys. Both reject negative and overflowing values.

Append the four Kotlin properties to `HostEvent` with zero defaults so existing positional fixtures remain source-compatible; production host events must always include the measured values.

- [ ] **Step 2: Run and observe RED**

```powershell
cargo test --test test_controller_event_frames
Set-Location android
.\gradlew.bat testDebugUnitTest --tests "*ControllerEventTest*"
Set-Location ..
```

Expected: properties/fields absent.

- [ ] **Step 3: Enable conservative octal PSRAM and diagnostics**

```text
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_80M=y
CONFIG_SPIRAM_BOOT_INIT=y
CONFIG_SPIRAM_USE_CAPS_ALLOC=y
```

Use `heap_caps_get_free_size()` and `heap_caps_get_largest_free_block()` outside HID callbacks. Do not move HID queues, DMA buffers, or USB objects to PSRAM.

- [ ] **Step 4: Full-clean build, flash, verify without BLE**

From `firmware/esp32s3_controller`:

```powershell
cmd /d /c "call C:\Espressif\esp-idf-v5.5.5-clean\export.bat >nul && idf.py fullclean build && idf.py -p COM11 flash"
```

Send `H\n` with DTR/RTS disabled. Require external heap near 8 MB, `kbd_sources>=3`, `open_fail=0`, `start_fail=0`, and zero critical queue drops. Confirm mouse and Bloody input before proceeding.

- [ ] **Step 5: Commit Task 4**

```powershell
git add firmware/esp32s3_controller/sdkconfig.defaults firmware/esp32s3_controller/sdkconfig firmware/esp32s3_controller/main/main.cpp firmware/esp32s3_controller/main/state_protocol.* android/app/src/main/java/com/periphmanager/android/transport/ControllerEvent.kt android/app/src/test/java/com/periphmanager/android/transport/ControllerEventTest.kt tests/test_controller_event_frames.rs
git commit -m "feat(firmware): reserve external memory for BLE host"
```

---

### Task 5: ESP NimBLE owner service and USB-priority lifecycle

**Files:**
- Create: `firmware/esp32s3_controller/main/ble_ids.hpp`
- Create: `firmware/esp32s3_controller/main/ble_owner_store.hpp`
- Create: `firmware/esp32s3_controller/main/ble_owner_store.cpp`
- Create: `firmware/esp32s3_controller/main/ble_transport.hpp`
- Create: `firmware/esp32s3_controller/main/ble_transport.cpp`
- Create: `firmware/common/ble_lifecycle_state.h`
- Create: `firmware/common/ble_lifecycle_state.c`
- Create: `firmware/common/tests/test_ble_lifecycle_state.c`
- Create: `firmware/common/ble_access_policy.h`
- Create: `firmware/common/ble_access_policy.c`
- Create: `firmware/common/tests/test_ble_access_policy.c`
- Modify: `firmware/common/CMakeLists.txt`
- Modify: `firmware/esp32s3_controller/main/main.cpp`
- Modify: `firmware/esp32s3_controller/main/CMakeLists.txt`
- Modify: `firmware/esp32s3_controller/sdkconfig.defaults`
- Modify generated: `firmware/esp32s3_controller/sdkconfig`

**Interfaces:**
- Produces `pm_ble_lifecycle_poll`, `pm_ble_access_check`, `ble_transport_init`, `ble_transport_service`, `ble_transport_suspend_for_usb_recovery`, `ble_transport_resume_after_usb_recovery`, `ble_transport_status`.
- Consumes Tasks 1-3 and the existing state-protocol callbacks.

- [ ] **Step 1: Add a failing lifecycle policy test**

```c
assert(pm_ble_lifecycle_poll(&s, PM_BLE_USB_STARTING) == PM_BLE_RADIO_OFF);
assert(pm_ble_lifecycle_poll(&s, PM_BLE_USB_STABLE) == PM_BLE_RADIO_START);
assert(pm_ble_lifecycle_poll(&s, PM_BLE_USB_ROOT_RECOVERY) == PM_BLE_RADIO_STOP);
assert(pm_ble_lifecycle_poll(&s, PM_BLE_USB_STABLE) == PM_BLE_RADIO_START);
```

An endpoint/control-pipe memory failure must produce `PM_BLE_RADIO_STOP_AND_REQUEST_USB_RECOVERY`.

In `test_ble_access_policy.c`, require literal decisions for the four security boundaries:

```c
assert(pm_ble_access_check(&owner, &owner_address, false, true, false) ==
       PM_BLE_ACCESS_REJECT_UNENCRYPTED);
assert(pm_ble_access_check(&owner, &owner_address, true, true, false) ==
       PM_BLE_ACCESS_ACCEPT_OWNER);
assert(pm_ble_access_check(&owner, &foreign_address, true, true, false) ==
       PM_BLE_ACCESS_REJECT_FOREIGN);
assert(pm_ble_access_check(NULL, &foreign_address, true, true, true) ==
       PM_BLE_ACCESS_ACCEPT_PAIRING_CANDIDATE);
```

- [ ] **Step 2: Run native tests and observe RED**

```powershell
cmake --build firmware/common/build-native-msvc-ble
ctest --test-dir firmware/common/build-native-msvc-ble --output-on-failure
```

Expected: lifecycle symbols absent.

- [ ] **Step 3: Implement GATT and security**

```cpp
ble_hs_cfg.sm_bonding = 1;
ble_hs_cfg.sm_sc = 1;
ble_hs_cfg.sm_mitm = 0;
ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
```

Register one write-with-response RX and one notify TX characteristic with the fixed UUIDs. Reject RX until `ble_gap_conn_find()` reports an encrypted matching owner. During the 60-second window, accept one successful bond, persist `peer_id_addr` in `pm1_ble`, close the window, and set the whitelist. Reject repeat/foreign pairing and delete foreign bonds.

Intercept exact line `YW` only in authorized BLE RX. Return success from the GATT write, schedule owner deletion on the BLE task, disconnect, delete NimBLE peer bond and owner record, and reopen pairing. Never pass it to `state_protocol_process_line`.

Use these defaults:

```text
CONFIG_BT_ENABLED=y
CONFIG_BT_NIMBLE_ENABLED=y
CONFIG_BT_NIMBLE_ROLE_CENTRAL=n
CONFIG_BT_NIMBLE_ROLE_OBSERVER=n
CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y
CONFIG_BT_NIMBLE_ROLE_BROADCASTER=y
CONFIG_BT_NIMBLE_GATT_SERVER=y
CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1
CONFIG_BT_NIMBLE_MAX_BONDS=1
CONFIG_BT_NIMBLE_MAX_CCCDS=1
CONFIG_BT_NIMBLE_NVS_PERSIST=y
CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y
CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU=256
CONFIG_BT_CTRL_BLE_MAX_ACT=1
```

- [ ] **Step 4: Wire queues, button, and USB lifecycle**

Poll GPIO0 with pull-up every 20 ms from the BLE/control task, never an ISR. Start NimBLE after `usb_startup_recovery_complete()`. Reply/event callbacks enqueue into separate Task 2 rings. TX drains replies first and fragments by `ble_att_mtu(conn_handle)-3`.

Before root recovery, suspend BLE and release transport buffers on the allowed recovery path; resume after USB becomes stable. Add BLE counters/watermarks to `H`, never from HID callback context.

- [ ] **Step 5: Build and run regressions**

```powershell
ctest --test-dir firmware/common/build-native-msvc-ble --output-on-failure
cargo test --test test_radio_usb_memory_contract --test test_edge_event_routing --test test_keyboard_packet_contract --test test_apex_runtime_contract
```

From the firmware directory:

```powershell
cmd /d /c "call C:\Espressif\esp-idf-v5.5.5-clean\export.bat >nul && idf.py fullclean build"
```

Expected: all pass; linker includes NimBLE and no Wi-Fi component.

- [ ] **Step 6: Flash and prove USB memory safety**

Flash COM11. Verify unowned silence; hold `BOOT` 2 seconds and observe a 60-second advertisement. Query `H` after radio start and require Corsair/Bloody interfaces and zero allocation failures. Recycle the whole hub during advertising; USB recovery completes before BLE resumes.

- [ ] **Step 7: Commit Task 5**

```powershell
git add firmware/common/ble_lifecycle_state.* firmware/common/ble_access_policy.* firmware/common/tests/test_ble_lifecycle_state.c firmware/common/tests/test_ble_access_policy.c firmware/common/CMakeLists.txt firmware/esp32s3_controller/main/ble_* firmware/esp32s3_controller/main/main.cpp firmware/esp32s3_controller/main/CMakeLists.txt firmware/esp32s3_controller/sdkconfig.defaults firmware/esp32s3_controller/sdkconfig
git commit -m "feat(firmware): add bonded BLE owner transport"
```

---

### Task 6: Android BLE byte-stream duplex

**Files:**
- Create: `android/app/src/main/java/com/periphmanager/android/transport/BleIds.kt`
- Create: `android/app/src/main/java/com/periphmanager/android/transport/BleStreamBuffer.kt`
- Create: `android/app/src/main/java/com/periphmanager/android/transport/BleGattSession.kt`
- Create: `android/app/src/main/java/com/periphmanager/android/transport/BlePm1Duplex.kt`
- Create: `android/app/src/test/java/com/periphmanager/android/transport/BleStreamBufferTest.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/transport/Pm1Duplex.kt`

**Interfaces:**
- Produces `BleStreamBuffer.offer/read/close`, `splitBleWrite(bytes, mtu)`, `BleGattSession`, and `BlePm1Duplex : Pm1Duplex`.
- Consumes a connected GATT session supplied by Task 7.

- [ ] **Step 1: Write failing JVM tests without Android mocks**

```kotlin
@Test fun mtu23SplitsAtTwentyPayloadBytes() {
    val bytes = ByteArray(45) { it.toByte() }
    assertEquals(listOf(20, 20, 5), splitBleWrite(bytes, 23).map(ByteArray::size))
}

@Test fun readsPreserveNotificationBytesAcrossCallerBuffers() {
    val stream = BleStreamBuffer()
    stream.offer("abc".encodeToByteArray())
    stream.offer("def\n".encodeToByteArray())
    val out = ByteArray(7)
    assertEquals(7, stream.read(out, 50))
    assertContentEquals("abcdef\n".encodeToByteArray(), out)
}
```

Add MTU 256, timeout, close-unblocks-read, write-after-close, ordered multi-notification tests.

- [ ] **Step 2: Run and observe RED**

```powershell
Set-Location android
.\gradlew.bat testDebugUnitTest --tests "*BleStreamBufferTest*"
Set-Location ..
```

Expected: classes/functions absent.

- [ ] **Step 3: Implement stream and GATT duplex**

```kotlin
class BlePm1Duplex(
    private val session: BleGattSession,
    private val incoming: BleStreamBuffer,
) : Pm1Duplex {
    override val label = "BLE"
    override fun read(buffer: ByteArray, timeoutMs: Int) = incoming.read(buffer, timeoutMs)
    override fun write(bytes: ByteArray, timeoutMs: Int) =
        session.writeAll(splitBleWrite(bytes, session.mtu), timeoutMs)
    override fun close() { incoming.close(); session.close() }
}

interface BleGattSession : Closeable {
    val mtu: Int
    fun writeAll(chunks: List<ByteArray>, timeoutMs: Int)
}
```

Place the interface in `BleGattSession.kt`; `BlePm1Duplex.kt` contains only the duplex implementation.

`writeAll` issues one `WRITE_TYPE_DEFAULT` operation at a time and waits for matching `onCharacteristicWrite`. Disconnect fails the current write and unblocks reads.

- [ ] **Step 4: Run Android tests and assemble**

```powershell
Set-Location android
.\gradlew.bat testDebugUnitTest assembleDebug
Set-Location ..
```

Expected: all tests and APK build pass.

- [ ] **Step 5: Commit Task 6**

```powershell
git add android/app/src/main/java/com/periphmanager/android/transport/BleIds.kt android/app/src/main/java/com/periphmanager/android/transport/BleStreamBuffer.kt android/app/src/main/java/com/periphmanager/android/transport/BleGattSession.kt android/app/src/main/java/com/periphmanager/android/transport/BlePm1Duplex.kt android/app/src/main/java/com/periphmanager/android/transport/Pm1Duplex.kt android/app/src/test/java/com/periphmanager/android/transport/BleStreamBufferTest.kt
git commit -m "feat(android): add BLE PM1 byte stream"
```

---

### Task 7: Android owner lifecycle and Wi-Fi removal

**Files:**
- Create: `android/app/src/main/java/com/periphmanager/android/BleConnectionStore.kt`
- Create: `android/app/src/main/java/com/periphmanager/android/transport/AndroidBleGattSession.kt`
- Create: `android/app/src/main/java/com/periphmanager/android/transport/BlePm1Transport.kt`
- Create: `android/app/src/test/java/com/periphmanager/android/transport/BleConnectionStateTest.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/MainActivity.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/ui/DashboardView.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/state/DeviceRepository.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/transport/Pm1Client.kt`
- Modify: `android/app/src/main/AndroidManifest.xml`
- Delete: `android/app/src/main/java/com/periphmanager/android/ConnectionStore.kt`
- Delete: `android/app/src/main/java/com/periphmanager/android/transport/WifiPm1Transport.kt`
- Delete: `android/app/src/main/java/com/periphmanager/android/transport/WifiSocketDuplex.kt`

**Interfaces:**
- Produces foreground-only `BlePm1Transport.start/stop`, USB/BLE selector, pair/reset actions, API 23-35 permission flow.
- Consumes Task 6, `Pm1Client`, `DeviceRepository.attach/detach`.

- [ ] **Step 1: Write failing pure lifecycle tests**

```kotlin
@Test fun foregroundBondedOwnerConnectsAndBackgroundStops() {
    val state = BleConnectionState()
    assertEquals(BleAction.START_SCAN, state.onForeground(true, bondedHint = true))
    assertEquals(BleAction.CONNECT, state.onScanMatch(isBonded = true, serviceMatches = true))
    assertEquals(BleAction.DISCONNECT, state.onBackground())
}

@Test fun foreignBondNeverBecomesPm1Session() {
    val state = BleConnectionState()
    state.onForeground(true, bondedHint = true)
    assertEquals(BleAction.IGNORE, state.onScanMatch(isBonded = false, serviceMatches = true))
}
```

Cover permission denial, user pairing scan, reconnect backoff capped at five seconds while foreground, and no retry after background.

- [ ] **Step 2: Run and observe RED**

```powershell
Set-Location android
.\gradlew.bat testDebugUnitTest --tests "*BleConnectionStateTest*"
Set-Location ..
```

Expected: lifecycle model absent.

- [ ] **Step 3: Implement Android Bluetooth lifecycle**

Use this permission split, requesting the matching runtime group before scan/connect:

```xml
<uses-feature android:name="android.hardware.bluetooth_le" android:required="false" />
<uses-permission android:name="android.permission.BLUETOOTH" android:maxSdkVersion="30" />
<uses-permission android:name="android.permission.BLUETOOTH_ADMIN" android:maxSdkVersion="30" />
<uses-permission android:name="android.permission.ACCESS_FINE_LOCATION" android:maxSdkVersion="30" />
<uses-permission android:name="android.permission.BLUETOOTH_SCAN" android:usesPermissionFlags="neverForLocation" />
<uses-permission android:name="android.permission.BLUETOOTH_CONNECT" />
```

Filter by service UUID. Normal reconnect accepts only a bonded device; explicit pairing mode may call system bonding.

Implement `AndroidBleGattSession : BleGattSession`. Negotiate MTU 256, discover services, enable TX notifications through CCCD, then construct `Pm1Client`. Do not call `repository.attach` before notifications are enabled. `onStop` closes BLE; `onStart` reconnects selected mode.

- [ ] **Step 4: Replace Wi-Fi UI/state**

Change `ConnectionMode` to `USB, BLE`. Replace Wi-Fi settings with `PAIR`, `FORGET OWNER`, and connection/bond status. Add `Pm1Client.resetBleOwner()` that writes raw `YW\n` once through `Pm1Duplex` without waiting for a PM1 line. The confirmed UI action is visible only for a connected BLE transport, expects disconnect, and returns to pairing UI.

The pairing screen states that physical button access authorizes the 60-second no-passkey Secure Connections window; it does not claim numeric-comparison MITM protection.

Remove `wifiAccess` from snapshot/repository/UI. Delete the three Wi-Fi files and remove `INTERNET`, `ACCESS_NETWORK_STATE`, `ACCESS_WIFI_STATE`. Add BLE feature/permissions with `required=false`.

- [ ] **Step 5: Enforce snapshot-before-mutation**

On BLE attach publish `connected=true, synchronizing=true`, start events, fetch runtime/parameters/host/capabilities, then set `synchronizing=false`. Every mutating repository action reports synchronization while true. Never replay local controller values.

- [ ] **Step 6: Run tests, assemble, and scan dead paths**

```powershell
Set-Location android
.\gradlew.bat testDebugUnitTest assembleDebug
Set-Location ..
rg -n "Wi-?Fi|WIFI|Wifi|wifiAccess|ACCESS_WIFI|INTERNET" android/app/src/main android/app/src/test
```

Expected: Gradle passes and `rg` returns no superseded path.

- [ ] **Step 7: Commit Task 7**

```powershell
git add android/app/src/main/AndroidManifest.xml android/app/src/main/java/com/periphmanager/android/BleConnectionStore.kt android/app/src/main/java/com/periphmanager/android/MainActivity.kt android/app/src/main/java/com/periphmanager/android/ui/DashboardView.kt android/app/src/main/java/com/periphmanager/android/state/DeviceRepository.kt android/app/src/main/java/com/periphmanager/android/transport/Pm1Client.kt android/app/src/main/java/com/periphmanager/android/transport/AndroidBleGattSession.kt android/app/src/main/java/com/periphmanager/android/transport/BlePm1Transport.kt android/app/src/test/java/com/periphmanager/android/transport/BleConnectionStateTest.kt
git diff --cached --name-only
git commit -m "feat(android): replace Wi-Fi with bonded BLE owner"
```

Before commit require every staged path to start with `android/app/src/`.

---

### Task 8: End-to-end PM1 behavior over BLE

**Files:**
- Modify: `android/app/src/main/java/com/periphmanager/android/transport/Pm1Client.kt`
- Modify: `android/app/src/main/java/com/periphmanager/android/state/DeviceRepository.kt`
- Create: `android/app/src/test/java/com/periphmanager/android/transport/Pm1BleContractTest.kt`
- Modify: `firmware/esp32s3_controller/main/ble_transport.cpp`
- Modify: `firmware/esp32s3_controller/main/state_protocol.cpp`
- Modify: `firmware/common/tests/test_protocol_transaction_owner.c`

**Interfaces:**
- Produces transport-independent reconnect sync, gap recovery, bind capture, hot commands, transfers, simultaneous PC/BLE behavior.
- Consumes completed ESP/Android BLE transports.

- [ ] **Step 1: Write an in-memory duplex contract test**

Use two connected in-memory byte endpoints, real `Pm1Client`, and a deterministic controller fixture emitting literal PM1 lines.

```kotlin
assertEquals("OK_SAKURA_V2", client.ping())
client.beginBindCapture(7)
controller.send(
    "PM1 EVENT boot=3 seq=9 kind=bind token=7 usage=4 label_b64=QQ==\n",
    fragments = listOf(1, 2, 5),
)
assertEquals("A", captured.get(1, TimeUnit.SECONDS).label)
```

Also test context change, multi-line parameters, sequence gap, resubscribe, and full refresh.

- [ ] **Step 2: Run and observe RED**

```powershell
Set-Location android
.\gradlew.bat testDebugUnitTest --tests "*Pm1BleContractTest*"
Set-Location ..
```

Expected: new fixture exposes transport assumptions or missing sync gate.

- [ ] **Step 3: Remove transport assumptions and add timing**

Keep `Pm1Client` byte-stream-only. Record monotonic request start/completion in `SessionConsole` without payload/archive content. Publish BLE command count, p95/p99, reconnects, RX oversize, queue high water.

Do not add response delays. Disconnect fails the command; reconnect refreshes a chip snapshot.

- [ ] **Step 4: Exercise concurrent ownership without impersonating the Android owner**

Extend the native transaction-owner test with literal route ID 2 (BLE), same-owner continuation, foreign-route `BUSY`, disconnect release, and a second acquire. Extend the Android in-memory controller fixture so a simulated PC update arrives between two BLE updates and both emitted snapshots converge on the last controller-applied value. Keep the real PC-plus-bonded-Android concurrency test in Task 9; do not pair a PC as a substitute owner.

- [ ] **Step 5: Run focused and complete software suites**

```powershell
Set-Location android
.\gradlew.bat testDebugUnitTest assembleDebug
Set-Location ..
cargo test --test test_edge_event_routing --test test_e2e_stress --test test_protocol_serialization --test test_apex_runtime_contract --test test_radio_usb_memory_contract
ctest --test-dir firmware/common/build-native-msvc-ble --output-on-failure
```

Expected: all pass without stale-context replay or local authority.

- [ ] **Step 6: Commit Task 8**

```powershell
git add android/app/src/main/java/com/periphmanager/android/transport/Pm1Client.kt android/app/src/main/java/com/periphmanager/android/state/DeviceRepository.kt android/app/src/test/java/com/periphmanager/android/transport/Pm1BleContractTest.kt firmware/esp32s3_controller/main/ble_transport.cpp firmware/esp32s3_controller/main/state_protocol.cpp firmware/common/tests/test_protocol_transaction_owner.c
git commit -m "test: verify PM1 parity across USB and BLE"
```

---

### Task 9: Final build, installation, hardware acceptance, cleanup

**Files:**
- Create: `tools/CAPTURE_BLE_ACCEPTANCE.ps1`
- Create: `docs/ble-owner-acceptance.md`
- Modify only after a reproduced failure: the smallest owning source/test pair from Tasks 1-8.

**Interfaces:**
- Produces repeatable logs and a hardware matrix for COM11, powered hub, Corsair Sabre Pro, Bloody Naraka, RP2040, Windows, Android.
- Consumes final ESP binary and Android APK.

- [ ] **Step 1: Write the safe acceptance script**

Open COM11 at 115200 with DTR/RTS disabled, issue `H`, timestamp samples, and collect logcat filtered to app process. Store under a timestamped `captures/ble-acceptance` directory.

```powershell
$appProcessId = (& adb shell pidof com.periphmanager.android).Trim()
if ([string]::IsNullOrWhiteSpace($appProcessId)) {
    throw 'Android app is not running'
}
```

Use explicit user prompts for physical plug/unplug and lock keys; never toggle power automatically.

- [ ] **Step 2: Run verification software gates**

From firmware directory:

```powershell
cmd /d /c "call C:\Espressif\esp-idf-v5.5.5-clean\export.bat >nul && idf.py fullclean build"
```

From repository root:

```powershell
Set-Location android
.\gradlew.bat clean testDebugUnitTest assembleDebug
Set-Location ..
cmd /d /c "call \"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat\" >nul && cmake -S firmware\common -B firmware\common\build-native-msvc-ble -G \"NMake Makefiles\" && cmake --build firmware\common\build-native-msvc-ble && ctest --test-dir firmware\common\build-native-msvc-ble --output-on-failure"
cargo test
git diff --check
```

Record exit codes. Identify pre-existing dirty-worktree failures separately.

- [ ] **Step 3: Flash and install**

```powershell
cmd /d /c "call C:\Espressif\esp-idf-v5.5.5-clean\export.bat >nul && idf.py -p COM11 flash"
adb devices
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

Do not change RP2040 firmware unless a separate reproduced defect requires it.

- [ ] **Step 4: Validate owner lifecycle**

Verify no-owner silence, 2-second pairing, 60-second expiry, foreground reconnect, background disconnect, foreign-phone rejection, app reset, physical 5-second reset, and profile/settings preservation.

- [ ] **Step 5: Run HID/BLE stress matrix**

With BLE disconnected, connected, and alongside PC control:

- boot with both devices and attach in either order;
- 100 unplug/replug cycles per device and whole hub;
- unplug while holding key/button and confirm release;
- type while spamming Num/Caps/Scroll Lock;
- one hour of 1000 Hz mouse, typing, bind capture, context changes, hot updates;
- 100 Android foreground reconnects;
- interrupt archive/profile transfers at each phase and confirm prior state.

Require zero `ESP_ERR_NO_MEM`, resets, watchdogs, stuck inputs, critical drops, or keyboard freezes. Require Bloody reinitialization, p95 <= 50 ms, p99 <= 100 ms, and client convergence.

- [ ] **Step 6: Remove superseded artifacts and document results**

```powershell
rg -n "Wi-?Fi|WIFI|Wifi|wifi_|esp_wifi|ACCESS_WIFI|NETWORK_ACCESS" firmware/esp32s3_controller android/app/src/main
rg -n "TO[D]O|TB[D]|FIXM[E]" firmware/common/ble_* firmware/common/protocol_transaction_owner.* firmware/esp32s3_controller/main/ble_* android/app/src/main/java/com/periphmanager/android/transport/Ble* tools/CAPTURE_BLE_ACCEPTANCE.ps1 docs/ble-owner-acceptance.md
```

Both scans must find no unfinished/rejected BLE transport path. Delete only artifacts created by this plan, never unrelated user files.

- [ ] **Step 7: Commit acceptance artifacts**

```powershell
git add tools/CAPTURE_BLE_ACCEPTANCE.ps1 docs/ble-owner-acceptance.md
git commit -m "docs: record BLE owner hardware acceptance"
```

Do not commit logs containing device addresses, Android identifiers, or controller archives.
