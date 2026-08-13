#include "gamepad_runtime.hpp"

#include <assert.h>
#include <stdint.h>
#include <string.h>

static gamepad_runtime_tx_frame_t take_output(gamepad_runtime_t *runtime) {
    gamepad_runtime_tx_frame_t output = {};
    assert(gamepad_runtime_take_tx_frame(runtime, &output));
    return output;
}

static bool keyboard_neutral(const pm_hid_keyboard_report_t &report) {
    static const pm_hid_keyboard_report_t neutral = {};
    return memcmp(&report, &neutral, sizeof(report)) == 0;
}

static pm_gamepad_state_t decode_gamepad(
    const gamepad_runtime_tx_frame_t &output, uint8_t *flags = nullptr) {
    pm_gamepad_parser_t parser = {};
    pm_gamepad_state_t state = {};
    uint16_t sequence = 0U;
    uint8_t decoded_flags = 0U;
    pm_gamepad_parse_result_t result = PM_GAMEPAD_PARSE_INCOMPLETE;

    assert(output.kind == GAMEPAD_RUNTIME_TX_GAMEPAD);
    pm_gamepad_parser_init(&parser);
    for (size_t index = 0U; index < PM_GAMEPAD_FRAME_SIZE; ++index) {
        result = pm_gamepad_parser_consume(
            &parser, output.gamepad_frame[index], &state,
            &sequence, &decoded_flags);
    }
    assert(result == PM_GAMEPAD_PARSE_ACCEPTED);
    if (flags != nullptr) {
        *flags = decoded_flags;
    }
    return state;
}

static void complete(gamepad_runtime_t *runtime,
                     const gamepad_runtime_tx_frame_t &output) {
    assert(gamepad_runtime_complete_tx_frame(runtime, output.token, true));
}

static void drain_initial_mouse_neutral(gamepad_runtime_t *runtime) {
    const gamepad_runtime_tx_frame_t output = take_output(runtime);
    uint8_t flags = 0U;
    const pm_gamepad_state_t state = decode_gamepad(output, &flags);
    assert(pm_gamepad_is_neutral(&state));
    assert((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U);
    complete(runtime, output);
    gamepad_runtime_tx_frame_t none = {};
    assert(!gamepad_runtime_take_tx_frame(runtime, &none));
}

static void drain_joystick_transition(gamepad_runtime_t *runtime) {
    gamepad_runtime_tx_frame_t output = take_output(runtime);
    assert(output.kind == GAMEPAD_RUNTIME_TX_MOUSE);
    assert(output.mouse_buttons == 0U && output.safety_neutral);
    complete(runtime, output);

    output = take_output(runtime);
    assert(output.kind == GAMEPAD_RUNTIME_TX_KEYBOARD);
    assert(keyboard_neutral(output.keyboard));
    assert(output.safety_neutral);
    complete(runtime, output);

    output = take_output(runtime);
    uint8_t flags = 0U;
    pm_gamepad_state_t state = decode_gamepad(output, &flags);
    assert(pm_gamepad_is_neutral(&state));
    assert((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U);
    complete(runtime, output);

    output = take_output(runtime);
    state = decode_gamepad(output, &flags);
    assert((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) == 0U);
    complete(runtime, output);
}

static void test_mouse_to_joystick_is_ordered_and_mapped(void) {
    gamepad_runtime_t runtime = {};
    pm_hid_keyboard_report_t keyboard = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;
    uint8_t flags = 0U;

    gamepad_runtime_init(&runtime, false);
    assert(gamepad_runtime_legacy_passthrough_enabled(&runtime));
    drain_initial_mouse_neutral(&runtime);

    keyboard.bytes[2] = PM_GAMEPAD_SOURCE_KEY_W;
    assert(gamepad_runtime_on_keyboard(&runtime, &keyboard, false));
    assert(gamepad_runtime_on_mouse(&runtime, 0x01U, 0, 0, 0, 0, false));
    assert(gamepad_runtime_set_mode(&runtime, true));
    assert(!gamepad_runtime_legacy_passthrough_enabled(&runtime));

    output = take_output(&runtime);
    assert(output.kind == GAMEPAD_RUNTIME_TX_MOUSE);
    assert(output.mouse_buttons == 0U && output.safety_neutral);
    complete(&runtime, output);
    output = take_output(&runtime);
    assert(output.kind == GAMEPAD_RUNTIME_TX_KEYBOARD);
    assert(keyboard_neutral(output.keyboard));
    complete(&runtime, output);
    output = take_output(&runtime);
    state = decode_gamepad(output, &flags);
    assert(pm_gamepad_is_neutral(&state));
    assert((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U);
    complete(&runtime, output);
    output = take_output(&runtime);
    state = decode_gamepad(output, &flags);
    assert(state.left_y == 32767);
    assert(state.right_trigger == 255U);
    assert((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) == 0U);
    complete(&runtime, output);
}

static void test_joystick_to_mouse_restores_latest_physical_snapshots(void) {
    gamepad_runtime_t runtime = {};
    pm_hid_keyboard_report_t keyboard = {};
    gamepad_runtime_tx_frame_t output;
    uint8_t flags = 0U;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);
    keyboard.bytes[2] = PM_GAMEPAD_SOURCE_KEY_SPACE;
    assert(!gamepad_runtime_on_keyboard(&runtime, &keyboard, false));
    assert(!gamepad_runtime_on_mouse(&runtime, 0x03U, 12, -7, 0, 0, false));

    /* Discard the newest regular joystick state before switching. */
    output = take_output(&runtime);
    (void)decode_gamepad(output, &flags);
    complete(&runtime, output);

    assert(gamepad_runtime_set_mode(&runtime, false));
    assert(!gamepad_runtime_legacy_passthrough_enabled(&runtime));
    output = take_output(&runtime);
    const pm_gamepad_state_t neutral = decode_gamepad(output, &flags);
    assert(pm_gamepad_is_neutral(&neutral));
    assert((flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U);
    complete(&runtime, output);
    output = take_output(&runtime);
    assert(output.kind == GAMEPAD_RUNTIME_TX_MOUSE);
    assert(output.mouse_buttons == 0U && output.safety_neutral);
    complete(&runtime, output);
    output = take_output(&runtime);
    assert(output.kind == GAMEPAD_RUNTIME_TX_KEYBOARD);
    assert(keyboard_neutral(output.keyboard));
    complete(&runtime, output);
    output = take_output(&runtime);
    assert(output.kind == GAMEPAD_RUNTIME_TX_MOUSE);
    assert(output.mouse_buttons == 0x03U && !output.safety_neutral);
    complete(&runtime, output);
    output = take_output(&runtime);
    assert(output.kind == GAMEPAD_RUNTIME_TX_KEYBOARD);
    assert(output.keyboard.bytes[2] == PM_GAMEPAD_SOURCE_KEY_SPACE);
    assert(!output.safety_neutral);
    complete(&runtime, output);
    assert(gamepad_runtime_legacy_passthrough_enabled(&runtime));
}

static void test_failed_transition_preserves_the_entire_previous_state(void) {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_t before;

    gamepad_runtime_init(&runtime, false);
    drain_initial_mouse_neutral(&runtime);
    runtime.mapping.radial_max = 0U;
    before = runtime;
    assert(!gamepad_runtime_set_mode(&runtime, true));
    assert(memcmp(&runtime, &before, sizeof(runtime)) == 0);
}

static void test_disconnect_clears_only_that_physical_device(void) {
    gamepad_runtime_t runtime = {};
    pm_hid_keyboard_report_t keyboard = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);
    keyboard.bytes[2] = PM_GAMEPAD_SOURCE_KEY_W;
    (void)gamepad_runtime_on_keyboard(&runtime, &keyboard, false);
    (void)gamepad_runtime_on_mouse(&runtime, 0x01U, 0, 0, 0, 0, false);
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.left_y == 32767 && state.right_trigger == 255U);
    complete(&runtime, output);

    (void)gamepad_runtime_on_keyboard(&runtime, nullptr, true);
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.left_y == 0 && state.right_trigger == 255U);
    complete(&runtime, output);

    (void)gamepad_runtime_on_mouse(&runtime, 0U, 0, 0, 0, 0, true);
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(pm_gamepad_is_neutral(&state));
    complete(&runtime, output);
}

static void test_mouse_vector_is_visible_then_released_and_retry_is_exact(void) {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_tx_frame_t first;
    gamepad_runtime_tx_frame_t retry;
    gamepad_runtime_tx_frame_t release;
    pm_gamepad_state_t state;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);
    assert(!gamepad_runtime_service(&runtime, 100U));
    (void)gamepad_runtime_on_mouse(&runtime, 0U, 10, -5, 0, 0, false);
    /* A 1000 Hz mouse commonly publishes an idle report before the UART task
     * can run.  It must not overwrite the accumulated physical movement. */
    (void)gamepad_runtime_on_mouse(&runtime, 0U, 0, 0, 0, 0, false);
    assert(gamepad_runtime_service(&runtime, 104U));
    first = take_output(&runtime);
    uint8_t flags = 0U;
    state = decode_gamepad(first, &flags);
    assert(state.right_x != 0 && state.right_y != 0);
    assert(flags == 0U);
    assert(gamepad_runtime_complete_tx_frame(&runtime, first.token, false));
    retry = take_output(&runtime);
    assert(memcmp(&first, &retry, sizeof(first)) == 0);
    complete(&runtime, retry);

    assert(gamepad_runtime_service(&runtime, 108U));
    release = take_output(&runtime);
    state = decode_gamepad(release, &flags);
    assert(state.right_x == 0 && state.right_y == 0);
    assert(flags == 0U);
    complete(&runtime, release);
}

static void test_mouse_reports_accumulate_before_uart_service(void) {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;
    uint8_t flags = 0U;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);
    assert(!gamepad_runtime_service(&runtime, 100U));
    (void)gamepad_runtime_on_mouse(&runtime, 0U, 1, 0, 0, 0, false);
    (void)gamepad_runtime_on_mouse(&runtime, 0U, 2, 0, 0, 0, false);
    (void)gamepad_runtime_on_mouse(&runtime, 0U, 0, 0, 0, 0, false);
    assert(gamepad_runtime_service(&runtime, 104U));
    output = take_output(&runtime);
    state = decode_gamepad(output, &flags);
    assert(flags == 0U);
    assert(state.right_x > 5000 && state.right_x < 5500);
    assert(state.right_y == 0);
    complete(&runtime, output);
}

static void test_joystick_keepalive_refreshes_a_held_key(void) {
    gamepad_runtime_t runtime = {};
    pm_hid_keyboard_report_t keyboard = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);
    assert(!gamepad_runtime_service(&runtime, 1000U));

    keyboard.bytes[2] = PM_GAMEPAD_SOURCE_KEY_W;
    assert(!gamepad_runtime_on_keyboard(&runtime, &keyboard, false));
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.left_y == INT16_MAX);
    complete(&runtime, output);

    assert(!gamepad_runtime_service(
        &runtime, 1000U + GAMEPAD_RUNTIME_KEEPALIVE_MS - 1U));
    assert(gamepad_runtime_service(
        &runtime, 1000U + GAMEPAD_RUNTIME_KEEPALIVE_MS));
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.left_y == INT16_MAX);
    complete(&runtime, output);

    assert(!gamepad_runtime_service(
        &runtime, 1000U + GAMEPAD_RUNTIME_KEEPALIVE_MS + 1U));
    assert(gamepad_runtime_service(
        &runtime, 1000U + GAMEPAD_RUNTIME_KEEPALIVE_MS * 2U));
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.left_y == INT16_MAX);
    complete(&runtime, output);
}

static void test_button_release_precedes_a_newer_repress(void) {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);
    (void)gamepad_runtime_on_mouse(&runtime, 0x01U, 0, 0, 0, 0, false);
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.right_trigger == 255U);
    complete(&runtime, output);

    (void)gamepad_runtime_on_mouse(&runtime, 0x00U, 0, 0, 0, 0, false);
    (void)gamepad_runtime_on_mouse(&runtime, 0x01U, 0, 0, 0, 0, false);
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.right_trigger == 0U);
    complete(&runtime, output);
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.right_trigger == 255U);
    complete(&runtime, output);
}

static void test_inventory_layer_keeps_xinput_and_maps_mouse_controls(void) {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;
    uint8_t flags = 0U;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);
    assert(gamepad_runtime_set_inventory_layer(&runtime, true));
    output = take_output(&runtime);
    complete(&runtime, output);
    assert(!gamepad_runtime_service(&runtime, 100U));

    (void)gamepad_runtime_on_mouse(&runtime, 0x01U, 8, -5, 0, 0, false);
    assert(gamepad_runtime_service(&runtime, 104U));
    output = take_output(&runtime);
    state = decode_gamepad(output, &flags);
    assert(flags == 0U);
    assert(state.left_x > 0 && state.left_y > 0);
    assert(state.right_x == 0 && state.right_y == 0);
    assert((state.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    assert(state.right_trigger == 0U);
    complete(&runtime, output);

    assert(gamepad_runtime_service(&runtime, 108U));
    output = take_output(&runtime);
    state = decode_gamepad(output, &flags);
    assert(flags == 0U);
    assert((state.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    assert(state.left_x == 0 && state.left_y == 0);
    complete(&runtime, output);

    (void)gamepad_runtime_on_mouse(&runtime, 0x02U, 0, 0, 0, 0, false);
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert((state.buttons2 & PM_GAMEPAD_B2_A) == 0U);
    assert((state.buttons2 & PM_GAMEPAD_B2_B) != 0U);
    assert(state.left_trigger == 0U && state.right_trigger == 0U);
    complete(&runtime, output);

    assert(gamepad_runtime_set_inventory_layer(&runtime, false));
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert((state.buttons2 & PM_GAMEPAD_B2_B) == 0U);
    assert(state.left_trigger == UINT8_MAX);
    complete(&runtime, output);
}

static void test_apex_jitter_uses_an_independent_generated_stick_layer(void) {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);

    ApexGamepadOutput jitter = {};
    jitter.right_x = -12288;
    jitter.right_y = -12288;
    jitter.pending = true;
    assert(gamepad_runtime_set_apex_layer(&runtime, &jitter));
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.right_x < 0);
    assert(state.right_y < 0);
    complete(&runtime, output);

    jitter.right_x = 12288;
    jitter.right_y = 12288;
    assert(gamepad_runtime_set_apex_layer(&runtime, &jitter));
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.right_x > 0);
    assert(state.right_y > 0);
    complete(&runtime, output);
}

static void test_mouse_jitter_is_calibrated_as_xinput_without_hid_scale(void) {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);

    ApexGamepadOutput jitter = {};
    jitter.mouse_jitter_x = -3;
    jitter.mouse_jitter_y = 3;
    jitter.mouse_jitter_hold_us = 4000U;
    jitter.pending = true;
    assert(gamepad_runtime_set_apex_layer(&runtime, &jitter));
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.right_x < -5000 && state.right_x > -5500);
    assert(state.right_y < -5000 && state.right_y > -5500);
    complete(&runtime, output);

    /* Clearing jitter removes only its generated velocity. It does not send
     * an opposite compensation or disturb the physical look base. */
    runtime.physical_look_x = 1800;
    runtime.physical_look_y = -900;
    jitter = {};
    jitter.pending = true;
    assert(gamepad_runtime_set_apex_layer(&runtime, &jitter));
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.right_x == 1800);
    assert(state.right_y == -900);
    complete(&runtime, output);
}

static void test_generated_forward_does_not_bias_physical_air_strafe(void) {
    gamepad_runtime_t runtime = {};
    pm_hid_keyboard_report_t keyboard = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);

    // Reproduce the movement sequence overlap: the physical keyboard already
    // holds W+A while Apex also owns a generated W phase.
    keyboard.bytes[2] = PM_GAMEPAD_SOURCE_KEY_W;
    keyboard.bytes[3] = PM_GAMEPAD_SOURCE_KEY_A;
    (void)gamepad_runtime_on_keyboard(&runtime, &keyboard, false);
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.left_x < 0 && state.left_y > 0);
    complete(&runtime, output);

    ApexGamepadOutput movement = {};
    movement.target_bits = APEX_GAMEPAD_TARGET_W;
    movement.pending = true;
    assert(gamepad_runtime_set_apex_layer(&runtime, &movement));
    output = take_output(&runtime);
    state = decode_gamepad(output);
    assert(state.left_x < 0 && state.left_y > 0);
    // Generated W must not be added a second time and turn an intended 45
    // degree air strafe into an almost-forward vector.
    const int32_t diagonal_error =
        state.left_y + static_cast<int32_t>(state.left_x);
    assert(diagonal_error >= -1 && diagonal_error <= 1);
    complete(&runtime, output);
}

static void test_translated_mouse_and_apex_jitter_are_composed_each_frame(void) {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_tx_frame_t output;
    pm_gamepad_state_t state;
    uint8_t flags = 0U;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);

    ApexGamepadOutput jitter = {};
    jitter.right_x = -12288;
    jitter.right_y = -12288;
    jitter.pending = true;
    assert(gamepad_runtime_set_apex_layer(&runtime, &jitter));
    output = take_output(&runtime);
    complete(&runtime, output);
    assert(!gamepad_runtime_service(&runtime, 100U));
    (void)gamepad_runtime_on_mouse(&runtime, 0U, 1, 0, 0, 0, false);
    assert(gamepad_runtime_service(&runtime, 104U));

    output = take_output(&runtime);
    state = decode_gamepad(output, &flags);
    assert(flags == 0U);
    assert(state.right_x > -10600 && state.right_x < -10400);
    assert(state.right_y == -12288);
    complete(&runtime, output);

    assert(gamepad_runtime_service(&runtime, 108U));
    output = take_output(&runtime);
    state = decode_gamepad(output, &flags);
    assert(flags == 0U);
    assert(state.right_x == -12288);
    assert(state.right_y == -12288);
    complete(&runtime, output);
}

static void test_jitter_stays_centered_near_physical_stick_boundary(void) {
    gamepad_runtime_t runtime = {};
    gamepad_runtime_tx_frame_t output;

    gamepad_runtime_init(&runtime, true);
    drain_joystick_transition(&runtime);
    runtime.physical_look_x = 32000;
    runtime.physical_look_y = 0;

    const int16_t amplitudes[] = {8192};
    for (const int16_t amplitude : amplitudes) {
        pm_gamepad_state_t positive;
        pm_gamepad_state_t negative;
        ApexGamepadOutput jitter = {};
        jitter.right_x = 0;
        jitter.right_y = amplitude;
        jitter.pending = true;
        assert(gamepad_runtime_set_apex_layer(&runtime, &jitter));
        output = take_output(&runtime);
        positive = decode_gamepad(output);
        complete(&runtime, output);

        jitter.right_x = 0;
        jitter.right_y = static_cast<int16_t>(-amplitude);
        assert(gamepad_runtime_set_apex_layer(&runtime, &jitter));
        output = take_output(&runtime);
        negative = decode_gamepad(output);
        complete(&runtime, output);

        // Clipping only the outward half creates drift. Both fitted phases
        // must remain centered around the user's physical look vector at
        // each component amplitude used by the continuous radial jitter.
        const int32_t center_x =
            static_cast<int32_t>(positive.right_x) + negative.right_x;
        const int32_t center_y =
            static_cast<int32_t>(positive.right_y) + negative.right_y;
        assert(center_x >= 63998 && center_x <= 64002);
        assert(center_y >= -2 && center_y <= 2);
    }
}

int main() {
    test_mouse_to_joystick_is_ordered_and_mapped();
    test_joystick_to_mouse_restores_latest_physical_snapshots();
    test_failed_transition_preserves_the_entire_previous_state();
    test_disconnect_clears_only_that_physical_device();
    test_mouse_vector_is_visible_then_released_and_retry_is_exact();
    test_mouse_reports_accumulate_before_uart_service();
    test_joystick_keepalive_refreshes_a_held_key();
    test_button_release_precedes_a_newer_repress();
    test_inventory_layer_keeps_xinput_and_maps_mouse_controls();
    test_apex_jitter_uses_an_independent_generated_stick_layer();
    test_mouse_jitter_is_calibrated_as_xinput_without_hid_scale();
    test_generated_forward_does_not_bias_physical_air_strafe();
    test_translated_mouse_and_apex_jitter_are_composed_each_frame();
    test_jitter_stays_centered_near_physical_stick_boundary();
    return 0;
}
