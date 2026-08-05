# Hidden HID channel diagnosis

## Reproduction

- HID enumeration contains the bridge interface `HID:046d:c08b #157832CC944B` at Usage Page `0xFF00`, Usage `0x0002`.
- A read-only direct query on `COM11` returned `PM1 CAPS 3014656 2965504 11068 4078874533`, proving that the CH343/ESP32 direct PM1 path is alive.
- A targeted, No-Touch HID probe sent MI_01 `Report ID 0x11` frames for reset and `Q`; the bridge produced no IN frame during the two-second response window.

## Root cause

The connected hardware is running firmware from before the final MI_01 transport alignment:

1. The old RP2040 bridge called `tud_hid_n_report(ITF_NUM_VENDOR, 0, frame, 20)`. MI_01 declares Report ID `0x11` and a 19-byte payload, so TinyUSB rejects the response and the Windows HID read waits until timeout.
2. The legacy Arduino ESP32 firmware still uses 115200 baud and only emits the mouse `0xA5` UART stream. The current RP2040 link requires the ESP-IDF `esp32s3_controller` firmware, 1,000,000 baud, and the framed `0x5A` command/response channel.

## Source fixes

- RP2040 output now uses `tud_hid_n_report(..., VENDOR_REPORT_ID_LONG, &tx_frame[1], PM1_FRAME_SIZE - 1)`.
- The desktop starts a HID session with the explicit reset handshake and uses the RP2040 reset flag `0x80` (matching firmware), instead of a zero-length probe.
- A regression test covers the report ID and payload-size contract.
- The desktop reset path itself was also corrected from the stale `0x20` flag to `0x80`; the previous path was never exercised because it was behind an unused probe helper.

## Required hardware update

Flash both artifacts before testing the hidden channel:

- `firmware/esp32s3_controller/build/esp32s3_controller.bin` (ESP32-S3 over COM11)
- `firmware/rp2040_mouse_bridge/build/rp2040_mouse_bridge.uf2` (RP2040 in BOOTSEL mode)

Builds are complete; no hardware was flashed during this diagnosis.
