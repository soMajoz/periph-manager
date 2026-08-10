#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PM_HID_KEYBOARD_LED_PACKET_START = 0xC5,
    PM_HID_KEYBOARD_LED_PAYLOAD_LENGTH = 1,
    PM_HID_KEYBOARD_LED_PACKET_SIZE = 5,
    PM_HID_KEYBOARD_LED_MASK = 0x1F,
};

typedef struct {
    uint8_t packet[PM_HID_KEYBOARD_LED_PACKET_SIZE];
    uint8_t length;
} pm_hid_keyboard_led_parser_t;

size_t pm_hid_keyboard_led_encode(uint8_t sequence, uint8_t led_mask,
                                  uint8_t *packet, size_t capacity);

void pm_hid_keyboard_led_parser_init(pm_hid_keyboard_led_parser_t *parser);

// Returns true only when a complete, CRC-valid frame was decoded. Noise,
// truncated frames and bad CRCs are discarded without exposing a stale mask.
bool pm_hid_keyboard_led_parser_consume(pm_hid_keyboard_led_parser_t *parser,
                                        uint8_t byte, uint8_t *led_mask);

#ifdef __cplusplus
}
#endif
