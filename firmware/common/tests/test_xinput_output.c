#include "xinput_output.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static pm_gamepad_state_t pressed_state(uint8_t tag) {
    const pm_gamepad_state_t state = {
        .buttons1 = tag,
        .buttons2 = PM_GAMEPAD_B2_A,
        .left_trigger = (uint8_t)(tag + 10U),
        .right_trigger = (uint8_t)(tag + 20U),
        .left_x = (int16_t)(1000 + tag),
        .left_y = (int16_t)(-1000 - tag),
        .right_x = (int16_t)(2000 + tag),
        .right_y = (int16_t)(-2000 - tag),
    };
    return state;
}

static pm_xinput_report_t take_report(xinput_output_t *output) {
    pm_xinput_report_t report;
    assert(xinput_output_take(output, &report));
    return report;
}

static void consume_initial_neutral(xinput_output_t *output) {
    const pm_xinput_report_t report = take_report(output);
    assert(report.report_id == 0U);
    assert(report.report_size == 20U);
    assert(report.buttons1 == 0U);
    assert(report.buttons2 == 0U);
    assert(!xinput_output_take(output, &(pm_xinput_report_t){0}));
}

static void test_regular_states_keep_only_the_latest_before_poll(void) {
    const pm_gamepad_state_t first = pressed_state(1U);
    const pm_gamepad_state_t second = pressed_state(2U);
    xinput_output_t output;
    pm_xinput_report_t report;

    xinput_output_init(&output);
    consume_initial_neutral(&output);
    assert(xinput_output_accept(&output, 10U, 1U, 0U, &first));
    assert(xinput_output_accept(&output, 11U, 2U, 0U, &second));
    report = take_report(&output);
    assert(report.buttons1 == second.buttons1);
    assert(report.left_x == second.left_x);
    assert(!xinput_output_take(&output, &report));
}

static void test_neutral_barrier_precedes_newer_pressed_state(void) {
    const pm_gamepad_state_t neutral = {0};
    const pm_gamepad_state_t pressed = pressed_state(3U);
    xinput_output_t output;
    pm_xinput_report_t report;

    xinput_output_init(&output);
    consume_initial_neutral(&output);
    assert(xinput_output_accept(
        &output, 20U, 1U, PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER, &neutral));
    assert(xinput_output_accept(&output, 21U, 2U, 0U, &pressed));
    report = take_report(&output);
    assert(report.buttons1 == 0U && report.buttons2 == 0U);
    report = take_report(&output);
    assert(report.buttons1 == pressed.buttons1);
}

static void test_rejected_usb_submission_retries_exact_report(void) {
    const pm_gamepad_state_t pressed = pressed_state(4U);
    xinput_output_t output;
    pm_xinput_report_t first;
    pm_xinput_report_t retry;

    xinput_output_init(&output);
    consume_initial_neutral(&output);
    assert(xinput_output_accept(&output, 30U, 1U, 0U, &pressed));
    first = take_report(&output);
    xinput_output_retry(&output);
    retry = take_report(&output);
    assert(memcmp(&first, &retry, sizeof(first)) == 0);
    assert(!xinput_output_take(&output, &retry));
}

static void test_transient_mouse_vector_precedes_newer_neutral_snapshot(void) {
    pm_gamepad_state_t movement = {0};
    pm_gamepad_state_t held = pressed_state(4U);
    xinput_output_t output;
    pm_xinput_report_t report;

    movement.right_x = 4000;
    movement.right_y = -2500;
    held.right_x = 0;
    held.right_y = 0;
    xinput_output_init(&output);
    consume_initial_neutral(&output);

    assert(xinput_output_accept(
        &output, 10U, 1U, PM_GAMEPAD_FRAME_FLAG_TRANSIENT, &movement));
    assert(xinput_output_accept(&output, 11U, 2U, 0U, &held));

    assert(xinput_output_take_at(&output, 10U, &report));
    assert(report.right_x == movement.right_x);
    assert(report.right_y == movement.right_y);
    assert(report.buttons1 == held.buttons1);

    assert(xinput_output_take_at(&output, 11U, &report));
    assert(report.right_x == movement.right_x);
    assert(report.right_y == movement.right_y);
    assert(report.buttons1 == held.buttons1);
    assert(!xinput_output_take_at(&output, 25U, &report));
    assert(xinput_output_take_at(&output, 26U, &report));
    assert(report.right_x == 0 && report.right_y == 0);
    assert(report.buttons1 == held.buttons1);
    assert(!xinput_output_take_at(&output, 27U, &report));
}

static void test_jitter_base_updates_without_refreezing_physical_mouse(void) {
    pm_gamepad_state_t movement = {0};
    pm_gamepad_state_t outward = {0};
    pm_gamepad_state_t returning = {0};
    xinput_output_t output;
    pm_xinput_report_t report;

    movement.right_x = 9000;
    movement.right_y = 3000;
    outward.right_x = -12000;
    outward.right_y = -12000;
    returning.right_x = 12000;
    returning.right_y = 12000;
    xinput_output_init(&output);
    consume_initial_neutral(&output);

    assert(xinput_output_accept(
        &output, 10U, 1U, PM_GAMEPAD_FRAME_FLAG_TRANSIENT, &movement));
    assert(xinput_output_accept(&output, 10U, 2U, 0U, &outward));
    assert(xinput_output_take_at(&output, 10U, &report));
    assert(report.right_x == -3000 && report.right_y == -9000);

    assert(xinput_output_accept(&output, 16U, 3U, 0U, &returning));
    assert(xinput_output_take_at(&output, 16U, &report));
    assert(report.right_x == 21000 && report.right_y == 15000);
    assert(!xinput_output_take_at(&output, 25U, &report));
    assert(xinput_output_take_at(&output, 26U, &report));
    assert(report.right_x == returning.right_x);
    assert(report.right_y == returning.right_y);
}

static void test_inventory_left_stick_transient_is_held_and_composed(void) {
    pm_gamepad_state_t movement = {0};
    pm_gamepad_state_t base = {0};
    xinput_output_t output;
    pm_xinput_report_t report;

    movement.left_x = 8192;
    movement.left_y = -4096;
    base.buttons2 = PM_GAMEPAD_B2_A;
    xinput_output_init(&output);
    consume_initial_neutral(&output);
    assert(xinput_output_accept(
        &output, 40U, 1U, PM_GAMEPAD_FRAME_FLAG_TRANSIENT, &movement));
    assert(xinput_output_accept(&output, 40U, 2U, 0U, &base));
    assert(xinput_output_take_at(&output, 40U, &report));
    assert(report.left_x == 8192 && report.left_y == -4096);
    assert((report.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    assert(xinput_output_take_at(&output, 41U, &report));
    assert(report.left_x == 8192 && report.left_y == -4096);
    assert(!xinput_output_take_at(&output, 55U, &report));
    assert(xinput_output_take_at(&output, 56U, &report));
    assert(report.left_x == 0 && report.left_y == 0);
}

static void test_transient_vectors_coalesce_to_latest_stick_state(void) {
    pm_gamepad_state_t first = {0};
    pm_gamepad_state_t second = {0};
    xinput_output_t output;
    pm_xinput_report_t report;

    first.right_x = 1000;
    first.right_y = -1500;
    second.right_x = 2000;
    second.right_y = -500;
    xinput_output_init(&output);
    consume_initial_neutral(&output);

    assert(xinput_output_accept(
        &output, 10U, 1U, PM_GAMEPAD_FRAME_FLAG_TRANSIENT, &first));
    assert(xinput_output_accept(
        &output, 11U, 2U, PM_GAMEPAD_FRAME_FLAG_TRANSIENT, &second));
    report = take_report(&output);
    assert(report.right_x == second.right_x);
    assert(report.right_y == second.right_y);
    report = take_report(&output);
    assert(report.right_x == 0 && report.right_y == 0);
    assert(!xinput_output_take(&output, &report));
}

static void test_continuous_transients_never_insert_zero_between_samples(void) {
    pm_gamepad_state_t movement = {0};
    pm_gamepad_state_t base = {0};
    xinput_output_t output;
    pm_xinput_report_t report;

    xinput_output_init(&output);
    consume_initial_neutral(&output);
    movement.right_x = -9000;
    movement.right_y = 7000;
    assert(xinput_output_accept(
        &output, 10U, 1U, PM_GAMEPAD_FRAME_FLAG_TRANSIENT, &movement));
    assert(xinput_output_accept(&output, 10U, 2U, 0U, &base));
    assert(xinput_output_take_at(&output, 10U, &report));
    assert(report.right_x == -9000 && report.right_y == 7000);
    assert(xinput_output_take_at(&output, 11U, &report));
    assert(report.right_x == -9000 && report.right_y == 7000);

    movement.right_x = -11000;
    assert(xinput_output_accept(
        &output, 12U, 3U, PM_GAMEPAD_FRAME_FLAG_TRANSIENT, &movement));
    assert(xinput_output_take_at(&output, 12U, &report));
    assert(report.right_x == -11000 && report.right_y == 7000);
    assert(!xinput_output_take_at(&output, 27U, &report));
    assert(xinput_output_take_at(&output, 28U, &report));
    assert(report.right_x == 0 && report.right_y == 0);
}

static void test_button_edges_update_during_a_held_camera_vector(void) {
    pm_gamepad_state_t movement = {0};
    pm_gamepad_state_t pressed = {0};
    pm_gamepad_state_t released = {0};
    xinput_output_t output;
    pm_xinput_report_t report;

    movement.right_x = -10000;
    movement.right_y = 8000;
    pressed.buttons2 = PM_GAMEPAD_B2_A;
    xinput_output_init(&output);
    consume_initial_neutral(&output);
    assert(xinput_output_accept(
        &output, 20U, 1U, PM_GAMEPAD_FRAME_FLAG_TRANSIENT, &movement));
    assert(xinput_output_take_at(&output, 20U, &report));

    assert(xinput_output_accept(&output, 21U, 2U, 0U, &pressed));
    assert(xinput_output_take_at(&output, 21U, &report));
    assert((report.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    assert(report.right_x == -10000 && report.right_y == 8000);

    assert(xinput_output_accept(&output, 22U, 3U, 0U, &released));
    assert(xinput_output_take_at(&output, 22U, &report));
    assert((report.buttons2 & PM_GAMEPAD_B2_A) == 0U);
    assert(report.right_x == -10000 && report.right_y == 8000);
}

static void test_stale_link_emits_exactly_one_neutral_barrier(void) {
    const pm_gamepad_state_t pressed = pressed_state(5U);
    xinput_output_t output;
    pm_xinput_report_t report;

    xinput_output_init(&output);
    consume_initial_neutral(&output);
    assert(xinput_output_accept(&output, 10U, 1U, 0U, &pressed));
    report = take_report(&output);
    assert(report.buttons1 == pressed.buttons1);

    assert(!xinput_output_service_stale(&output, 109U, 100U));
    assert(!xinput_output_take(&output, &report));
    assert(xinput_output_service_stale(&output, 110U, 100U));
    report = take_report(&output);
    assert(report.buttons1 == 0U && report.buttons2 == 0U);
    assert(!xinput_output_service_stale(&output, 500U, 100U));
    assert(!xinput_output_take(&output, &report));
}

static void test_stale_link_starts_a_new_sequence_session(void) {
    const pm_gamepad_state_t before_reset = pressed_state(7U);
    const pm_gamepad_state_t after_reset = pressed_state(8U);
    xinput_output_t output;
    pm_xinput_report_t report;

    xinput_output_init(&output);
    consume_initial_neutral(&output);
    assert(xinput_output_accept(&output, 10U, 500U, 0U, &before_reset));
    report = take_report(&output);
    assert(report.buttons1 == before_reset.buttons1);

    assert(xinput_output_service_stale(&output, 110U, 100U));
    report = take_report(&output);
    assert(report.buttons1 == 0U && report.buttons2 == 0U);

    /* An ESP reboot restarts its frame counter at zero. */
    assert(xinput_output_accept(&output, 111U, 0U, 0U, &after_reset));
    report = take_report(&output);
    assert(report.buttons1 == after_reset.buttons1);
}

static void feed_parser_into_output(pm_gamepad_parser_t *parser,
                                    xinput_output_t *output,
                                    const uint8_t frame[PM_GAMEPAD_FRAME_SIZE],
                                    uint32_t now_ms) {
    size_t index;

    for (index = 0; index < PM_GAMEPAD_FRAME_SIZE; ++index) {
        pm_gamepad_state_t state;
        uint16_t sequence = 0U;
        uint8_t flags = 0U;
        const pm_gamepad_parse_result_t result = pm_gamepad_parser_consume(
            parser, frame[index], &state, &sequence, &flags);
        if (result == PM_GAMEPAD_PARSE_ACCEPTED) {
            assert(xinput_output_accept(output, now_ms, sequence, flags,
                                        &state));
        }
    }
}

static void test_mount_unmount_bad_crc_and_rollback_cannot_create_pressed(void) {
    const pm_gamepad_state_t pressed = pressed_state(6U);
    xinput_output_t output;
    pm_gamepad_parser_t parser;
    pm_xinput_report_t report;
    uint8_t frame[PM_GAMEPAD_FRAME_SIZE];

    xinput_output_init(&output);
    consume_initial_neutral(&output);
    pm_gamepad_parser_init(&parser);

    assert(pm_gamepad_frame_encode(10U, 0U, &pressed, frame));
    feed_parser_into_output(&parser, &output, frame, 1U);
    report = take_report(&output);
    assert(report.buttons1 == pressed.buttons1);

    assert(pm_gamepad_frame_encode(11U, 0U, &pressed, frame));
    frame[10] ^= 0x80U;
    feed_parser_into_output(&parser, &output, frame, 2U);
    assert(!xinput_output_take(&output, &report));

    assert(pm_gamepad_frame_encode(9U, 0U, &pressed, frame));
    feed_parser_into_output(&parser, &output, frame, 3U);
    assert(!xinput_output_take(&output, &report));
    assert(!xinput_output_accept(&output, 3U, 9U, 0U, &pressed));

    /* Both USB unmount and the following mount reinitialize to neutral. */
    xinput_output_init(&output);
    report = take_report(&output);
    assert(report.buttons1 == 0U && report.buttons2 == 0U);
    xinput_output_init(&output);
    report = take_report(&output);
    assert(report.buttons1 == 0U && report.buttons2 == 0U);
}

int main(void) {
    test_regular_states_keep_only_the_latest_before_poll();
    test_neutral_barrier_precedes_newer_pressed_state();
    test_rejected_usb_submission_retries_exact_report();
    test_transient_mouse_vector_precedes_newer_neutral_snapshot();
    test_jitter_base_updates_without_refreezing_physical_mouse();
    test_inventory_left_stick_transient_is_held_and_composed();
    test_transient_vectors_coalesce_to_latest_stick_state();
    test_continuous_transients_never_insert_zero_between_samples();
    test_button_edges_update_during_a_held_camera_vector();
    test_stale_link_emits_exactly_one_neutral_barrier();
    test_stale_link_starts_a_new_sequence_session();
    test_mount_unmount_bad_crc_and_rollback_cannot_create_pressed();
    return 0;
}
