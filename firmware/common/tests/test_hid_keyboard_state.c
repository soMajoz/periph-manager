#include "hid_keyboard_state.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static pm_hid_keyboard_report_t report_from_bytes(const uint8_t bytes[8]) {
    pm_hid_keyboard_report_t report;
    memcpy(report.bytes, bytes, sizeof(report.bytes));
    return report;
}

static void assert_report_eq(const pm_hid_keyboard_report_t *actual,
                             const uint8_t expected[8]) {
    assert(memcmp(actual->bytes, expected, 8U) == 0);
}

static void test_normalize_copies_exact_boot_report(void) {
    const uint8_t source[] = {0x05, 0x00, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09};
    const uint8_t expected[] = {0x05, 0x00, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09};
    pm_hid_keyboard_report_t report;

    assert(hid_keyboard_normalize_boot(source, sizeof(source), false, 0U, &report));
    assert_report_eq(&report, expected);
}

static void test_normalize_strips_matching_report_id(void) {
    const uint8_t source[] = {0x42, 0xA1, 0x00, 0x04, 0x05, 0x00, 0x00, 0x00, 0x00};
    const uint8_t expected[] = {0xA1, 0x00, 0x04, 0x05, 0x00, 0x00, 0x00, 0x00};
    pm_hid_keyboard_report_t report;

    assert(hid_keyboard_normalize_boot(source, sizeof(source), true, 0x42U, &report));
    assert_report_eq(&report, expected);
}

static void test_normalize_rejects_truncated_and_wrong_id(void) {
    const uint8_t plain_short[] = {0x00, 0x00, 0x04, 0x05, 0x06, 0x07, 0x08};
    const uint8_t plain_long[] = {0x00, 0x00, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A};
    const uint8_t id_short[] = {0x42, 0x00, 0x00, 0x04, 0x05, 0x06, 0x07, 0x08};
    const uint8_t id_long[] = {0x42, 0x00, 0x00, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A};
    const uint8_t wrong_id[] = {0x41, 0x00, 0x00, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09};
    pm_hid_keyboard_report_t report;

    assert(!hid_keyboard_normalize_boot(plain_short, sizeof(plain_short), false, 0U, &report));
    assert(!hid_keyboard_normalize_boot(plain_long, sizeof(plain_long), false, 0U, &report));
    assert(!hid_keyboard_normalize_boot(id_short, sizeof(id_short), true, 0x42U, &report));
    assert(!hid_keyboard_normalize_boot(id_long, sizeof(id_long), true, 0x42U, &report));
    assert(!hid_keyboard_normalize_boot(wrong_id, sizeof(wrong_id), true, 0x42U, &report));
}

static void test_multiple_physical_sources_are_merged_without_duplicates(void) {
    const pm_hid_keyboard_report_t sources[3] = {
        {{0x02U, 0U, 0x04U, 0x05U, 0U, 0U, 0U, 0U}},
        {{0x01U, 0U, 0x05U, 0x06U, 0U, 0U, 0U, 0U}},
        {{0U}},
    };
    pm_hid_keyboard_report_t merged = {{0U}};

    assert(hid_keyboard_merge_sources(sources, 3U, &merged));
    assert(merged.bytes[0] == 0x03U);
    assert(merged.bytes[2] == 0x04U);
    assert(merged.bytes[3] == 0x05U);
    assert(merged.bytes[4] == 0x06U);
    assert(merged.bytes[5] == 0U);
}

static void test_disconnected_source_can_be_cleared_without_releasing_other_source(void) {
    pm_hid_keyboard_report_t sources[2] = {
        {{0U, 0U, 0x04U, 0U, 0U, 0U, 0U, 0U}},
        {{0U, 0U, 0x05U, 0U, 0U, 0U, 0U, 0U}},
    };
    pm_hid_keyboard_report_t merged = {{0U}};

    memset(&sources[0], 0, sizeof(sources[0]));
    assert(hid_keyboard_merge_sources(sources, 2U, &merged));
    assert(merged.bytes[2] == 0x05U);
    assert(merged.bytes[3] == 0U);
}

static void test_layers_or_modifiers_and_deduplicate(void) {
    const uint8_t physical_bytes[] = {0x01, 0x00, 0x04, 0x04, 0x05, 0x00, 0x00, 0x00};
    const uint8_t generated_bytes[] = {0x40, 0x00, 0x05, 0x06, 0x06, 0x07, 0x00, 0x00};
    const uint8_t expected[] = {0x41, 0x00, 0x04, 0x05, 0x06, 0x07, 0x00, 0x00};
    hid_keyboard_layers_t layers;
    pm_hid_keyboard_report_t physical = report_from_bytes(physical_bytes);
    pm_hid_keyboard_report_t generated = report_from_bytes(generated_bytes);
    pm_hid_keyboard_report_t merged;

    hid_keyboard_layers_init(&layers);
    assert(hid_keyboard_layers_set_physical(&layers, &physical));
    assert(hid_keyboard_layers_set_generated(&layers, &generated));
    assert(hid_keyboard_layers_take_merged(&layers, &merged));
    assert_report_eq(&merged, expected);
}

static void test_layers_preserve_physical_order_before_generated_keys(void) {
    const uint8_t physical_bytes[] = {0x00, 0x00, 0x09, 0x04, 0x08, 0x00, 0x00, 0x00};
    const uint8_t generated_bytes[] = {0x00, 0x00, 0x04, 0x07, 0x09, 0x06, 0x00, 0x00};
    const uint8_t expected[] = {0x00, 0x00, 0x09, 0x04, 0x08, 0x07, 0x06, 0x00};
    hid_keyboard_layers_t layers;
    pm_hid_keyboard_report_t physical = report_from_bytes(physical_bytes);
    pm_hid_keyboard_report_t generated = report_from_bytes(generated_bytes);
    pm_hid_keyboard_report_t merged;

    hid_keyboard_layers_init(&layers);
    assert(hid_keyboard_layers_set_physical(&layers, &physical));
    assert(hid_keyboard_layers_set_generated(&layers, &generated));
    assert(hid_keyboard_layers_take_merged(&layers, &merged));
    assert_report_eq(&merged, expected);
}

static void test_layers_propagate_physical_rollover(void) {
    const uint8_t physical_bytes[] = {0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01};
    const uint8_t generated_bytes[] = {0x20, 0x00, 0x04, 0x05, 0x00, 0x00, 0x00, 0x00};
    const uint8_t expected[] = {0x20, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01};
    hid_keyboard_layers_t layers;
    pm_hid_keyboard_report_t physical = report_from_bytes(physical_bytes);
    pm_hid_keyboard_report_t generated = report_from_bytes(generated_bytes);
    pm_hid_keyboard_report_t merged;

    hid_keyboard_layers_init(&layers);
    assert(hid_keyboard_layers_set_physical(&layers, &physical));
    assert(hid_keyboard_layers_set_generated(&layers, &generated));
    assert(hid_keyboard_layers_take_merged(&layers, &merged));
    assert_report_eq(&merged, expected);
}

static void test_layers_truncate_generated_overflow(void) {
    const uint8_t physical_bytes[] = {0x00, 0x00, 0x04, 0x05, 0x06, 0x07, 0x08, 0x00};
    const uint8_t generated_bytes[] = {0x00, 0x00, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E};
    const uint8_t expected[] = {0x00, 0x00, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09};
    hid_keyboard_layers_t layers;
    pm_hid_keyboard_report_t physical = report_from_bytes(physical_bytes);
    pm_hid_keyboard_report_t generated = report_from_bytes(generated_bytes);
    pm_hid_keyboard_report_t merged;

    hid_keyboard_layers_init(&layers);
    assert(hid_keyboard_layers_set_physical(&layers, &physical));
    assert(hid_keyboard_layers_set_generated(&layers, &generated));
    assert(hid_keyboard_layers_take_merged(&layers, &merged));
    assert_report_eq(&merged, expected);
}

static void test_layers_only_publish_changed_merged_state_and_clear_physical(void) {
    const uint8_t physical_bytes[] = {0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t generated_bytes[] = {0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t expected_pressed[] = {0x02, 0x00, 0x04, 0x05, 0x00, 0x00, 0x00, 0x00};
    const uint8_t expected_generated[] = {0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00};
    hid_keyboard_layers_t layers;
    pm_hid_keyboard_report_t physical = report_from_bytes(physical_bytes);
    pm_hid_keyboard_report_t generated = report_from_bytes(generated_bytes);
    pm_hid_keyboard_report_t merged;

    hid_keyboard_layers_init(&layers);
    assert(hid_keyboard_layers_set_physical(&layers, &physical));
    assert(hid_keyboard_layers_set_generated(&layers, &generated));
    assert(hid_keyboard_layers_take_merged(&layers, &merged));
    assert_report_eq(&merged, expected_pressed);
    assert(!hid_keyboard_layers_take_merged(&layers, &merged));
    assert(!hid_keyboard_layers_set_generated(&layers, &generated));
    assert(hid_keyboard_layers_clear_physical(&layers));
    assert(hid_keyboard_layers_take_merged(&layers, &merged));
    assert_report_eq(&merged, expected_generated);
}

static void test_output_holds_state_and_suppresses_duplicates(void) {
    const uint8_t pressed_bytes[] = {0x10, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t pressed_expected[] = {0x10, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
    hid_keyboard_output_state_t output;
    pm_hid_keyboard_report_t pressed = report_from_bytes(pressed_bytes);
    pm_hid_keyboard_report_t report;

    hid_keyboard_output_init(&output);
    assert(!hid_keyboard_output_take(&output, &report));
    assert(hid_keyboard_output_set(&output, &pressed));
    assert(hid_keyboard_output_take(&output, &report));
    assert_report_eq(&report, pressed_expected);
    assert(!hid_keyboard_output_take(&output, &report));
    assert(!hid_keyboard_output_set(&output, &pressed));
    assert(!hid_keyboard_output_take(&output, &report));
}

static void test_output_publishes_explicit_release(void) {
    const uint8_t pressed_bytes[] = {0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t neutral[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    hid_keyboard_output_state_t output;
    pm_hid_keyboard_report_t pressed = report_from_bytes(pressed_bytes);
    pm_hid_keyboard_report_t release = report_from_bytes(neutral);
    pm_hid_keyboard_report_t report;

    hid_keyboard_output_init(&output);
    assert(hid_keyboard_output_set(&output, &pressed));
    assert(hid_keyboard_output_take(&output, &report));
    assert(hid_keyboard_output_set(&output, &release));
    assert(hid_keyboard_output_take(&output, &report));
    assert_report_eq(&report, neutral);
}

static void test_output_force_neutral_after_mount_or_reset(void) {
    const uint8_t pressed_bytes[] = {0x20, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
    const uint8_t neutral[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    hid_keyboard_output_state_t output;
    pm_hid_keyboard_report_t pressed = report_from_bytes(pressed_bytes);
    pm_hid_keyboard_report_t report;

    hid_keyboard_output_init(&output);
    assert(hid_keyboard_output_set(&output, &pressed));
    hid_keyboard_output_force_neutral(&output);
    assert(hid_keyboard_output_take(&output, &report));
    assert_report_eq(&report, neutral);
    hid_keyboard_output_force_neutral(&output);
    assert(hid_keyboard_output_take(&output, &report));
    assert_report_eq(&report, neutral);
}

static void test_output_retries_a_report_rejected_by_usb(void) {
    const uint8_t pressed_bytes[] = {0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
    hid_keyboard_output_state_t output;
    pm_hid_keyboard_report_t pressed = report_from_bytes(pressed_bytes);
    pm_hid_keyboard_report_t report;

    hid_keyboard_output_init(&output);
    assert(hid_keyboard_output_set(&output, &pressed));
    assert(hid_keyboard_output_take(&output, &report));
    hid_keyboard_output_retry(&output);
    assert(hid_keyboard_output_take(&output, &report));
    assert_report_eq(&report, pressed_bytes);
    assert(!hid_keyboard_output_take(&output, &report));
}

int main(void) {
    test_normalize_copies_exact_boot_report();
    test_normalize_strips_matching_report_id();
    test_normalize_rejects_truncated_and_wrong_id();
    test_multiple_physical_sources_are_merged_without_duplicates();
    test_disconnected_source_can_be_cleared_without_releasing_other_source();
    test_layers_or_modifiers_and_deduplicate();
    test_layers_preserve_physical_order_before_generated_keys();
    test_layers_propagate_physical_rollover();
    test_layers_truncate_generated_overflow();
    test_layers_only_publish_changed_merged_state_and_clear_physical();
    test_output_holds_state_and_suppresses_duplicates();
    test_output_publishes_explicit_release();
    test_output_force_neutral_after_mount_or_reset();
    test_output_retries_a_report_rejected_by_usb();
    return 0;
}
