#include "hid_keyboard_led_protocol.h"

#include <string.h>

static uint8_t keyboard_led_crc8(const uint8_t *data, size_t length)
{
    uint8_t crc = 0;
    for (size_t index = 0; index < length; ++index) {
        crc ^= data[index];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80u) != 0
                      ? (uint8_t)((crc << 1u) ^ 0x07u)
                      : (uint8_t)(crc << 1u);
        }
    }
    return crc;
}

size_t pm_hid_keyboard_led_encode(uint8_t sequence, uint8_t led_mask,
                                  uint8_t *packet, size_t capacity)
{
    if (packet == NULL || capacity < PM_HID_KEYBOARD_LED_PACKET_SIZE) {
        return 0;
    }
    packet[0] = PM_HID_KEYBOARD_LED_PACKET_START;
    packet[1] = PM_HID_KEYBOARD_LED_PAYLOAD_LENGTH;
    packet[2] = sequence;
    packet[3] = led_mask & PM_HID_KEYBOARD_LED_MASK;
    packet[4] = keyboard_led_crc8(&packet[1], 3);
    return PM_HID_KEYBOARD_LED_PACKET_SIZE;
}

void pm_hid_keyboard_led_parser_init(pm_hid_keyboard_led_parser_t *parser)
{
    if (parser != NULL) {
        memset(parser, 0, sizeof(*parser));
    }
}

static void retain_embedded_start(pm_hid_keyboard_led_parser_t *parser)
{
    for (uint8_t index = 1; index < parser->length; ++index) {
        if (parser->packet[index] == PM_HID_KEYBOARD_LED_PACKET_START) {
            const uint8_t retained = (uint8_t)(parser->length - index);
            memmove(parser->packet, &parser->packet[index], retained);
            parser->length = retained;
            return;
        }
    }
    parser->length = 0;
}

bool pm_hid_keyboard_led_parser_consume(pm_hid_keyboard_led_parser_t *parser,
                                        uint8_t byte, uint8_t *led_mask)
{
    if (parser == NULL || led_mask == NULL) {
        return false;
    }
    if (parser->length == 0) {
        if (byte == PM_HID_KEYBOARD_LED_PACKET_START) {
            parser->packet[0] = byte;
            parser->length = 1;
        }
        return false;
    }

    parser->packet[parser->length++] = byte;
    if (parser->length == 2 &&
        parser->packet[1] != PM_HID_KEYBOARD_LED_PAYLOAD_LENGTH) {
        retain_embedded_start(parser);
        return false;
    }
    if (parser->length < PM_HID_KEYBOARD_LED_PACKET_SIZE) {
        return false;
    }

    const bool valid = parser->packet[4] == keyboard_led_crc8(&parser->packet[1], 3);
    if (valid) {
        *led_mask = parser->packet[3] & PM_HID_KEYBOARD_LED_MASK;
        parser->length = 0;
        return true;
    }
    retain_embedded_start(parser);
    return false;
}
