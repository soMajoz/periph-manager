#include "hid_keyboard_led_protocol.h"

#include <assert.h>
#include <string.h>

static void test_encode_and_fragmented_decode(void)
{
    uint8_t packet[PM_HID_KEYBOARD_LED_PACKET_SIZE] = {0};
    assert(pm_hid_keyboard_led_encode(0xC5, 0xFF, packet, sizeof(packet)) ==
           PM_HID_KEYBOARD_LED_PACKET_SIZE);
    assert(packet[0] == PM_HID_KEYBOARD_LED_PACKET_START);
    assert(packet[1] == PM_HID_KEYBOARD_LED_PAYLOAD_LENGTH);
    assert(packet[2] == 0xC5);
    assert(packet[3] == PM_HID_KEYBOARD_LED_MASK);

    pm_hid_keyboard_led_parser_t parser;
    pm_hid_keyboard_led_parser_init(&parser);
    uint8_t mask = 0;
    for (size_t index = 0; index + 1 < sizeof(packet); ++index) {
        assert(!pm_hid_keyboard_led_parser_consume(&parser, packet[index], &mask));
    }
    assert(pm_hid_keyboard_led_parser_consume(
        &parser, packet[sizeof(packet) - 1], &mask));
    assert(mask == PM_HID_KEYBOARD_LED_MASK);
}

static void test_noise_bad_crc_and_resync(void)
{
    uint8_t bad[PM_HID_KEYBOARD_LED_PACKET_SIZE] = {0};
    uint8_t good[PM_HID_KEYBOARD_LED_PACKET_SIZE] = {0};
    assert(pm_hid_keyboard_led_encode(1, 0x01, bad, sizeof(bad)) == sizeof(bad));
    assert(pm_hid_keyboard_led_encode(2, 0x06, good, sizeof(good)) == sizeof(good));
    bad[4] ^= 0x80;

    pm_hid_keyboard_led_parser_t parser;
    pm_hid_keyboard_led_parser_init(&parser);
    uint8_t mask = 0;
    const uint8_t noise[] = {0x00, 0x3D, 0xA5, 0xB5};
    for (size_t index = 0; index < sizeof(noise); ++index) {
        assert(!pm_hid_keyboard_led_parser_consume(&parser, noise[index], &mask));
    }
    for (size_t index = 0; index < sizeof(bad); ++index) {
        assert(!pm_hid_keyboard_led_parser_consume(&parser, bad[index], &mask));
    }
    for (size_t index = 0; index < sizeof(good); ++index) {
        const bool decoded = pm_hid_keyboard_led_parser_consume(&parser, good[index], &mask);
        assert(decoded == (index + 1 == sizeof(good)));
    }
    assert(mask == 0x06);
}

static void test_embedded_start_recovers_truncated_frame(void)
{
    uint8_t good[PM_HID_KEYBOARD_LED_PACKET_SIZE] = {0};
    assert(pm_hid_keyboard_led_encode(9, 0x02, good, sizeof(good)) == sizeof(good));

    pm_hid_keyboard_led_parser_t parser;
    pm_hid_keyboard_led_parser_init(&parser);
    uint8_t mask = 0;
    assert(!pm_hid_keyboard_led_parser_consume(
        &parser, PM_HID_KEYBOARD_LED_PACKET_START, &mask));
    assert(!pm_hid_keyboard_led_parser_consume(&parser, 0x01, &mask));
    assert(!pm_hid_keyboard_led_parser_consume(&parser, 0x77, &mask));
    for (size_t index = 0; index < sizeof(good); ++index) {
        const bool decoded = pm_hid_keyboard_led_parser_consume(&parser, good[index], &mask);
        assert(decoded == (index + 1 == sizeof(good)));
    }
    assert(mask == 0x02);
}

int main(void)
{
    test_encode_and_fragmented_decode();
    test_noise_bad_crc_and_resync();
    test_embedded_start_recovers_truncated_frame();
    return 0;
}
