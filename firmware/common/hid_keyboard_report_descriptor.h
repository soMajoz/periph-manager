#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hid_keyboard_state.h"

typedef struct {
    bool valid;
    bool has_report_id;
    uint8_t report_id;
    uint16_t report_bit_length;
    uint16_t modifier_bit_offset;
    uint16_t key_bitmap_bit_offset;
    uint16_t key_usage_minimum;
    uint16_t key_usage_maximum;
} pm_hid_keyboard_nkro_layout_t;

#ifdef __cplusplus
extern "C" {
#endif

// Returns true only when the descriptor declares a non-constant Output item on
// the HID LED usage page. This prevents keyboard LED reports from being sent to
// vendor or mouse-only interfaces of a composite gaming device.
bool pm_hid_report_descriptor_has_keyboard_led_output(
    const uint8_t *descriptor, size_t descriptor_length);

// Finds a keyboard report that encodes modifiers and ordinary keys as
// variable one-bit fields (NKRO). Report-ID bytes are outside the bit offsets
// stored in the returned layout.
bool pm_hid_report_descriptor_parse_keyboard_nkro(
    const uint8_t *descriptor, size_t descriptor_length,
    pm_hid_keyboard_nkro_layout_t *layout);

// Converts the descriptor-selected NKRO report into the 8-byte boot-shaped
// state used by the ESP32 -> RP2040 transport. More than six simultaneous
// ordinary keys is represented by HID ErrorRollOver in all six slots.
bool pm_hid_keyboard_normalize_nkro(
    const pm_hid_keyboard_nkro_layout_t *layout,
    const uint8_t *data, size_t length,
    pm_hid_keyboard_report_t *out);

#ifdef __cplusplus
}
#endif
