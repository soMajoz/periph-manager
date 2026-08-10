#include "hid_keyboard_report_descriptor.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_bloody_boot_interface_declares_led_output(void)
{
    static const uint8_t descriptor[] = {
        0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0,
        0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08,
        0x81, 0x02, 0x75, 0x08, 0x95, 0x01, 0x81, 0x01, 0x95, 0x05,
        0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02,
        0x95, 0x01, 0x75, 0x03, 0x91, 0x01, 0x95, 0x06, 0x75, 0x08,
        0x15, 0x00, 0x25, 0xA4, 0x05, 0x07, 0x19, 0x00, 0x29, 0xA4,
        0x81, 0x00, 0xC0,
    };
    assert(pm_hid_report_descriptor_has_keyboard_led_output(
        descriptor, sizeof(descriptor)));
}

static void test_non_led_and_constant_outputs_are_rejected(void)
{
    static const uint8_t vendor_output[] = {
        0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0x91, 0x02, 0xC0,
    };
    static const uint8_t constant_led_output[] = {
        0x05, 0x08, 0x91, 0x01,
    };
    assert(!pm_hid_report_descriptor_has_keyboard_led_output(
        vendor_output, sizeof(vendor_output)));
    assert(!pm_hid_report_descriptor_has_keyboard_led_output(
        constant_led_output, sizeof(constant_led_output)));
}

static void test_global_push_pop_and_malformed_items_are_bounded(void)
{
    static const uint8_t restored_led_page[] = {
        0x05, 0x08, 0xA4, 0x06, 0x00, 0xFF, 0xB4, 0x91, 0x02,
    };
    static const uint8_t truncated_short_item[] = {0x06, 0x08};
    static const uint8_t truncated_long_item[] = {0xFE, 0x04, 0x00, 0x01};
    assert(pm_hid_report_descriptor_has_keyboard_led_output(
        restored_led_page, sizeof(restored_led_page)));
    assert(!pm_hid_report_descriptor_has_keyboard_led_output(
        truncated_short_item, sizeof(truncated_short_item)));
    assert(!pm_hid_report_descriptor_has_keyboard_led_output(
        truncated_long_item, sizeof(truncated_long_item)));
    assert(!pm_hid_report_descriptor_has_keyboard_led_output(NULL, 0));
}

static void test_bloody_nkro_layout_is_parsed_and_normalized(void)
{
    // The first collection from Bloody Naraka MI_02: report ID 1, E0-E7
    // modifier bits, followed by usages 00-97 as a 152-bit key bitmap.
    static const uint8_t descriptor[] = {
        0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01,
        0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
        0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
        0x05, 0x07, 0x19, 0x00, 0x29, 0x97, 0x15, 0x00,
        0x25, 0x01, 0x75, 0x01, 0x96, 0x98, 0x00, 0x81,
        0x02, 0xC0,
    };
    pm_hid_keyboard_nkro_layout_t layout = {0};
    pm_hid_keyboard_report_t normalized = {{0}};
    uint8_t report[21] = {0};

    assert(pm_hid_report_descriptor_parse_keyboard_nkro(
        descriptor, sizeof(descriptor), &layout));
    assert(layout.valid);
    assert(layout.has_report_id);
    assert(layout.report_id == 1);
    assert(layout.modifier_bit_offset == 0);
    assert(layout.key_bitmap_bit_offset == 8);
    assert(layout.key_usage_minimum == 0);
    assert(layout.key_usage_maximum == 0x97);
    assert(layout.report_bit_length == 160);

    report[0] = 1;
    report[1] = 0x02; // Left Shift.
    report[2 + (0x04 / 8)] |= (uint8_t)(1U << (0x04 % 8)); // A.
    report[2 + (0x1D / 8)] |= (uint8_t)(1U << (0x1D % 8)); // Z.
    assert(pm_hid_keyboard_normalize_nkro(
        &layout, report, sizeof(report), &normalized));
    assert(normalized.bytes[0] == 0x02);
    assert(normalized.bytes[1] == 0);
    assert(normalized.bytes[2] == 0x04);
    assert(normalized.bytes[3] == 0x1D);
}

static void test_nkro_rejects_wrong_id_truncation_and_rolls_over(void)
{
    static const uint8_t descriptor[] = {
        0x05, 0x07, 0x85, 0x01,
        0x19, 0xE0, 0x29, 0xE7, 0x75, 0x01, 0x95, 0x08,
        0x81, 0x02,
        0x19, 0x00, 0x29, 0x0F, 0x75, 0x01, 0x95, 0x10,
        0x81, 0x02,
    };
    pm_hid_keyboard_nkro_layout_t layout = {0};
    pm_hid_keyboard_report_t normalized = {{0}};
    uint8_t report[] = {1, 0, 0xF0, 0x0F};

    assert(pm_hid_report_descriptor_parse_keyboard_nkro(
        descriptor, sizeof(descriptor), &layout));
    report[0] = 2;
    assert(!pm_hid_keyboard_normalize_nkro(
        &layout, report, sizeof(report), &normalized));
    report[0] = 1;
    assert(!pm_hid_keyboard_normalize_nkro(
        &layout, report, sizeof(report) - 1, &normalized));
    assert(pm_hid_keyboard_normalize_nkro(
        &layout, report, sizeof(report), &normalized));
    for (size_t index = 2; index < sizeof(normalized.bytes); ++index) {
        assert(normalized.bytes[index] == 1);
    }
}

static void test_boot_array_descriptor_is_not_misclassified_as_nkro(void)
{
    static const uint8_t descriptor[] = {
        0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x75, 0x01,
        0x95, 0x08, 0x81, 0x02,
        0x75, 0x08, 0x95, 0x01, 0x81, 0x01,
        0x19, 0x00, 0x29, 0xA4, 0x75, 0x08, 0x95, 0x06,
        0x81, 0x00,
    };
    pm_hid_keyboard_nkro_layout_t layout = {0};
    assert(!pm_hid_report_descriptor_parse_keyboard_nkro(
        descriptor, sizeof(descriptor), &layout));
    assert(!layout.valid);
}

int main(void)
{
    test_bloody_boot_interface_declares_led_output();
    test_non_led_and_constant_outputs_are_rejected();
    test_global_push_pop_and_malformed_items_are_bounded();
    test_bloody_nkro_layout_is_parsed_and_normalized();
    test_nkro_rejects_wrong_id_truncation_and_rolls_over();
    test_boot_array_descriptor_is_not_misclassified_as_nkro();
    puts("hid_keyboard_report_descriptor tests passed");
    return 0;
}
