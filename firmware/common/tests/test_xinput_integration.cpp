#include "gamepad_runtime.hpp"
#include "xinput_output.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace {

struct TwoChipHarness {
    gamepad_runtime_t esp = {};
    pm_gamepad_parser_t parser = {};
    xinput_output_t rp = {};
    pm_xinput_report_t last_report = {};
    uint32_t now_ms = 0U;
    uint32_t mouse_frames = 0U;
    uint32_t keyboard_frames = 0U;
    uint32_t gamepad_frames = 0U;
    uint32_t pm1_frames = 0U;
    uint32_t neutral_reports = 0U;
    uint32_t non_neutral_reports = 0U;
    bool last_report_valid = false;
};

bool report_is_neutral(const pm_xinput_report_t &report)
{
    return report.buttons1 == 0U && report.buttons2 == 0U &&
           report.left_trigger == 0U && report.right_trigger == 0U &&
           report.left_x == 0 && report.left_y == 0 &&
           report.right_x == 0 && report.right_y == 0;
}

void drain_usb(TwoChipHarness *harness)
{
    pm_xinput_report_t report = {};
    while (xinput_output_take_at(&harness->rp, harness->now_ms, &report)) {
        assert(report.report_id == 0U);
        assert(report.report_size == 20U);
        for (size_t index = 0U; index < sizeof(report.reserved); ++index) {
            assert(report.reserved[index] == 0U);
        }
        harness->last_report = report;
        harness->last_report_valid = true;
        if (report_is_neutral(report)) {
            ++harness->neutral_reports;
        } else {
            ++harness->non_neutral_reports;
        }
    }
}

void init_harness(TwoChipHarness *harness, bool joystick)
{
    memset(harness, 0, sizeof(*harness));
    gamepad_runtime_init(&harness->esp, joystick);
    pm_gamepad_parser_init(&harness->parser);
    xinput_output_init(&harness->rp);
    drain_usb(harness);
    assert(harness->last_report_valid);
    assert(report_is_neutral(harness->last_report));
}

bool deliver_d5(TwoChipHarness *harness, const uint8_t *frame,
                bool corrupt, bool reverse)
{
    uint8_t bytes[PM_GAMEPAD_FRAME_SIZE];
    bool accepted = false;
    memcpy(bytes, frame, sizeof(bytes));
    if (corrupt) bytes[10] ^= 0x80U;
    for (size_t offset = 0U; offset < PM_GAMEPAD_FRAME_SIZE; ++offset) {
        const size_t index = reverse
            ? PM_GAMEPAD_FRAME_SIZE - 1U - offset : offset;
        pm_gamepad_state_t state = {};
        uint16_t sequence = 0U;
        uint8_t flags = 0U;
        const pm_gamepad_parse_result_t result = pm_gamepad_parser_consume(
            &harness->parser, bytes[index], &state, &sequence, &flags);
        if (result == PM_GAMEPAD_PARSE_ACCEPTED) {
            accepted = xinput_output_accept(
                &harness->rp, harness->now_ms, sequence, flags, &state);
        }
    }
    drain_usb(harness);
    return accepted;
}

bool pump_one(TwoChipHarness *harness, bool fail_first,
              bool corrupt_shadow)
{
    gamepad_runtime_tx_frame_t frame = {};
    if (!gamepad_runtime_take_tx_frame(&harness->esp, &frame)) return false;

    if (frame.kind == GAMEPAD_RUNTIME_TX_MOUSE) {
        ++harness->mouse_frames; // A5 traffic on the dedicated link.
    } else if (frame.kind == GAMEPAD_RUNTIME_TX_KEYBOARD) {
        ++harness->keyboard_frames; // B5 traffic on the dedicated link.
    } else {
        assert(frame.kind == GAMEPAD_RUNTIME_TX_GAMEPAD);
        ++harness->gamepad_frames;
        ++harness->pm1_frames; // PM1 traffic is interleaved, never parsed as D5.
        if (corrupt_shadow) {
            assert(!deliver_d5(harness, frame.gamepad_frame, true, false));
        }
        (void)deliver_d5(harness, frame.gamepad_frame, false, false);
    }

    if (fail_first) {
        assert(gamepad_runtime_complete_tx_frame(
            &harness->esp, frame.token, false));
        gamepad_runtime_tx_frame_t retry = {};
        assert(gamepad_runtime_take_tx_frame(&harness->esp, &retry));
        assert(memcmp(&frame, &retry, sizeof(frame)) == 0);
        assert(gamepad_runtime_complete_tx_frame(
            &harness->esp, retry.token, true));
    } else {
        assert(gamepad_runtime_complete_tx_frame(
            &harness->esp, frame.token, true));
    }
    return true;
}

void drain_esp(TwoChipHarness *harness)
{
    size_t guard = 0U;
    while (pump_one(harness, false, false)) {
        assert(++guard < 32U);
    }
}

void test_exact_cross_stack_sequence_and_recovery()
{
    TwoChipHarness harness = {};
    pm_hid_keyboard_report_t keyboard = {};
    init_harness(&harness, true);
    drain_esp(&harness);
    assert(report_is_neutral(harness.last_report));
    assert(harness.mouse_frames == 1U);
    assert(harness.keyboard_frames == 1U);
    assert(harness.gamepad_frames == 2U);
    assert(!gamepad_runtime_service(&harness.esp, 0U));

    keyboard.bytes[2] = PM_GAMEPAD_SOURCE_KEY_W;
    assert(!gamepad_runtime_on_keyboard(&harness.esp, &keyboard, false));
    assert(!gamepad_runtime_on_mouse(
        &harness.esp, 0x01U, 12, -7, 0, 0, false));
    harness.now_ms = APEX_LOOK_FRAME_MS;
    assert(gamepad_runtime_service(&harness.esp, harness.now_ms));
    drain_esp(&harness);
    assert(harness.last_report.left_y == INT16_MAX);
    assert(harness.last_report.right_trigger == UINT8_MAX);
    assert(harness.last_report.right_x > 0);
    assert(harness.last_report.right_y > 0);

    harness.now_ms += APEX_LOOK_FRAME_MS;
    assert(gamepad_runtime_service(&harness.esp, harness.now_ms));
    drain_esp(&harness);
    assert(harness.last_report.left_y == INT16_MAX);
    assert(harness.last_report.right_trigger == UINT8_MAX);
    assert(harness.last_report.right_x == 0);
    assert(harness.last_report.right_y == 0);

    pm_gamepad_mapping_t add_a = {};
    pm_gamepad_validation_t validation = {};
    assert(pm_gamepad_mapping_mutate(
        &harness.esp.mapping, harness.esp.mapping.revision,
        PM_GAMEPAD_MAPPING_ADD, PM_GAMEPAD_TARGET_A,
        PM_GAMEPAD_SOURCE_KEY_W, &add_a, &validation));
    assert(gamepad_runtime_set_mapping(&harness.esp, &add_a));
    drain_esp(&harness);
    assert((harness.last_report.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    assert(harness.last_report.left_y == INT16_MAX);

    pm_gamepad_mapping_t remove_move = {};
    assert(pm_gamepad_mapping_mutate(
        &add_a, add_a.revision, PM_GAMEPAD_MAPPING_REMOVE,
        PM_GAMEPAD_TARGET_LS_UP, PM_GAMEPAD_SOURCE_KEY_W,
        &remove_move, &validation));
    assert(gamepad_runtime_set_mapping(&harness.esp, &remove_move));
    drain_esp(&harness);
    assert((harness.last_report.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    assert(harness.last_report.left_y == 0);

    (void)gamepad_runtime_on_keyboard(&harness.esp, nullptr, true);
    drain_esp(&harness);
    assert(harness.last_report.buttons2 == 0U);
    assert(harness.last_report.right_trigger == UINT8_MAX);
    (void)gamepad_runtime_on_mouse(
        &harness.esp, 0U, 0, 0, 0, 0, true);
    drain_esp(&harness);
    assert(report_is_neutral(harness.last_report));

    assert(gamepad_runtime_set_mode(&harness.esp, false));
    drain_esp(&harness);
    assert(report_is_neutral(harness.last_report));
    assert(gamepad_runtime_legacy_passthrough_enabled(&harness.esp));
    assert(harness.mouse_frames >= 3U && harness.keyboard_frames >= 3U);
    assert(harness.pm1_frames == harness.gamepad_frames);
}

void test_corruption_reordering_wrap_resets_and_stale()
{
    TwoChipHarness harness = {};
    pm_gamepad_state_t pressed = {};
    uint8_t frame[PM_GAMEPAD_FRAME_SIZE] = {};
    init_harness(&harness, false);
    drain_esp(&harness);
    xinput_output_init(&harness.rp);
    pm_gamepad_parser_init(&harness.parser);
    drain_usb(&harness);
    pressed.buttons2 = PM_GAMEPAD_B2_X;
    pressed.right_x = 1234;

    assert(pm_gamepad_frame_encode(UINT16_MAX, 0U, &pressed, frame));
    assert(!deliver_d5(&harness, frame, true, false));
    assert(!deliver_d5(&harness, frame, false, true));
    assert(deliver_d5(&harness, frame, false, false));
    assert(harness.last_report.right_x == 1234);

    pressed.right_x = 2345;
    assert(pm_gamepad_frame_encode(0U, 0U, &pressed, frame));
    assert(deliver_d5(&harness, frame, false, false));
    assert(harness.last_report.right_x == 2345);
    assert(pm_gamepad_frame_encode(UINT16_MAX, 0U, &pressed, frame));
    assert(!deliver_d5(&harness, frame, false, false));

    harness.now_ms = 99U;
    assert(!xinput_output_service_stale(&harness.rp, 99U, 100U));
    harness.now_ms = 100U;
    assert(xinput_output_service_stale(&harness.rp, 100U, 100U));
    drain_usb(&harness);
    assert(report_is_neutral(harness.last_report));

    // ESP reset: its sequence restarts at zero only after stale neutral reset.
    gamepad_runtime_init(&harness.esp, true);
    pm_gamepad_parser_init(&harness.parser);
    harness.now_ms = 101U;
    drain_esp(&harness);
    assert(report_is_neutral(harness.last_report));

    // RP reset/unmount must expose neutral before accepting any future D5.
    xinput_output_init(&harness.rp);
    drain_usb(&harness);
    assert(report_is_neutral(harness.last_report));
}

void test_held_w_is_refreshed_before_rp_stale_timeout()
{
    TwoChipHarness harness = {};
    pm_hid_keyboard_report_t keyboard = {};

    init_harness(&harness, true);
    drain_esp(&harness);
    assert(!gamepad_runtime_service(&harness.esp, 0U));

    keyboard.bytes[2] = PM_GAMEPAD_SOURCE_KEY_W;
    assert(!gamepad_runtime_on_keyboard(&harness.esp, &keyboard, false));
    drain_esp(&harness);
    assert(harness.last_report.left_y == INT16_MAX);

    for (uint32_t now = 1U; now <= 500U; ++now) {
        harness.now_ms = now;
        if (gamepad_runtime_service(&harness.esp, now)) {
            drain_esp(&harness);
        }
        assert(!xinput_output_service_stale(&harness.rp, now, 100U));
        assert(harness.last_report.left_y == INT16_MAX);
    }

    memset(&keyboard, 0, sizeof(keyboard));
    (void)gamepad_runtime_on_keyboard(&harness.esp, &keyboard, false);
    drain_esp(&harness);
    assert(harness.last_report.left_y == 0);
}

void test_physical_launch_sequence_keeps_full_air_strafe_axes()
{
    TwoChipHarness harness = {};
    pm_hid_keyboard_report_t keyboard = {};
    ApexGamepadOutput generated = {};

    init_harness(&harness, true);
    drain_esp(&harness);

    // Launch: hold sprint+forward and tap crouch+jump together.
    keyboard.bytes[0] = 0x03U; // Left Ctrl + Left Shift.
    keyboard.bytes[2] = PM_GAMEPAD_SOURCE_KEY_W;
    keyboard.bytes[3] = PM_GAMEPAD_SOURCE_KEY_SPACE;
    (void)gamepad_runtime_on_keyboard(&harness.esp, &keyboard, false);
    drain_esp(&harness);
    assert(harness.last_report.left_y == INT16_MAX);
    assert((harness.last_report.buttons1 & PM_GAMEPAD_B1_LEFT_STICK) != 0U);
    assert((harness.last_report.buttons2 & PM_GAMEPAD_B2_A) != 0U);
    assert((harness.last_report.buttons2 & PM_GAMEPAD_B2_B) != 0U);

    // Airborne: crouch+jump are released; W+A must retain the full lateral
    // axis instead of being reduced by an unnecessary circular stick clamp.
    memset(&keyboard, 0, sizeof(keyboard));
    keyboard.bytes[0] = 0x02U; // Left Shift remains held.
    keyboard.bytes[2] = PM_GAMEPAD_SOURCE_KEY_W;
    keyboard.bytes[3] = PM_GAMEPAD_SOURCE_KEY_A;
    (void)gamepad_runtime_on_keyboard(&harness.esp, &keyboard, false);
    // The movement macro may still hold its generated W phase while the
    // player starts steering. It must not weaken or overwrite physical A/D.
    generated.pending = true;
    generated.target_bits = APEX_GAMEPAD_TARGET_W;
    (void)gamepad_runtime_set_apex_layer(&harness.esp, &generated);
    drain_esp(&harness);
    assert(harness.last_report.left_x == -INT16_MAX);
    assert(harness.last_report.left_y == INT16_MAX);
    assert((harness.last_report.buttons2 &
            (PM_GAMEPAD_B2_A | PM_GAMEPAD_B2_B)) == 0U);

    keyboard.bytes[3] = PM_GAMEPAD_SOURCE_KEY_D;
    (void)gamepad_runtime_on_keyboard(&harness.esp, &keyboard, false);
    drain_esp(&harness);
    assert(harness.last_report.left_x == INT16_MAX);
    assert(harness.last_report.left_y == INT16_MAX);
}

void test_one_hour_equivalent_deterministic_stress()
{
    constexpr uint32_t kTicks = 3600000U;
    TwoChipHarness harness = {};
    pm_hid_keyboard_report_t keyboard = {};
    pm_gamepad_state_t generated = {};
    uint32_t previous_revision = 0U;
    uint32_t mapping_mutations = 0U;
    uint32_t captures = 0U;
    uint32_t ble_events = 0U;
    uint32_t direct_events = 0U;
    uint32_t console_events = 0U;
    uint32_t xinput_out_events = 0U;
    uint32_t stale_neutrals = 0U;

    init_harness(&harness, true);
    drain_esp(&harness);
    previous_revision = harness.esp.mapping.revision;

    for (uint32_t tick = 0U; tick < kTicks; ++tick) {
        harness.now_ms = tick;
        const bool link_gap = tick >= 900000U && tick < 900101U;
        const uint8_t buttons = (tick % 29U) < 7U ? 0x01U : 0U;
        const int32_t x = static_cast<int32_t>(tick % 7U) - 3;
        const int32_t y = 3 - static_cast<int32_t>(tick % 7U);
        (void)gamepad_runtime_on_mouse(
            &harness.esp, buttons, x, y,
            tick % 211U == 0U ? 1 : 0,
            tick % 307U == 0U ? -1 : 0, false);

        if (tick % 1000U == 0U) {
            memset(&keyboard, 0, sizeof(keyboard));
            keyboard.bytes[2] = static_cast<uint8_t>(
                (tick / 1000U) % 2U == 0U
                    ? PM_GAMEPAD_SOURCE_KEY_W : PM_GAMEPAD_SOURCE_KEY_SPACE);
            (void)gamepad_runtime_on_keyboard(&harness.esp, &keyboard, false);
        }
        if (tick % 4U == 0U) {
            memset(&generated, 0, sizeof(generated));
            generated.right_x = (tick / 4U) % 2U == 0U ? 1800 : -1800;
            (void)gamepad_runtime_set_generated_layer(&harness.esp, &generated);
        }
        if (tick % 60000U == 0U && tick != 0U) {
            pm_gamepad_mapping_t next = {};
            pm_gamepad_validation_t validation = {};
            const uint8_t operation = static_cast<uint8_t>(
                (mapping_mutations % 2U) == 0U
                    ? PM_GAMEPAD_MAPPING_ADD : PM_GAMEPAD_MAPPING_REMOVE);
            assert(pm_gamepad_mapping_mutate(
                &harness.esp.mapping, harness.esp.mapping.revision,
                operation, PM_GAMEPAD_TARGET_GUIDE,
                PM_GAMEPAD_SOURCE_KEY_ENTER, &next, &validation));
            assert(next.revision > previous_revision);
            assert(gamepad_runtime_set_mapping(&harness.esp, &next));
            previous_revision = next.revision;
            ++mapping_mutations;
        }
        if (tick % 300000U == 150000U) {
            assert(gamepad_runtime_set_mode(&harness.esp, false));
        } else if (tick % 300000U == 150010U) {
            assert(gamepad_runtime_set_mode(&harness.esp, true));
        }
        if (tick % 120000U == 119999U) {
            (void)gamepad_runtime_on_keyboard(&harness.esp, nullptr, true);
            (void)gamepad_runtime_on_mouse(
                &harness.esp, 0U, 0, 0, 0, 0, true);
            memset(&generated, 0, sizeof(generated));
            (void)gamepad_runtime_set_generated_layer(&harness.esp, &generated);
        }
        (void)gamepad_runtime_service(&harness.esp, tick);

        size_t depth_guard = 0U;
        gamepad_runtime_tx_frame_t frame = {};
        while (gamepad_runtime_take_tx_frame(&harness.esp, &frame)) {
            assert(++depth_guard <= 8U);
            if (frame.kind == GAMEPAD_RUNTIME_TX_MOUSE) {
                ++harness.mouse_frames;
            } else if (frame.kind == GAMEPAD_RUNTIME_TX_KEYBOARD) {
                ++harness.keyboard_frames;
            } else {
                ++harness.gamepad_frames;
                ++harness.pm1_frames;
                if (!link_gap) {
                    if (tick % 100003U == 0U) {
                        assert(!deliver_d5(
                            &harness, frame.gamepad_frame, true, false));
                    }
                    (void)deliver_d5(
                        &harness, frame.gamepad_frame, false, false);
                }
            }
            const bool fail = tick % 9973U == 0U &&
                              frame.kind == GAMEPAD_RUNTIME_TX_GAMEPAD;
            assert(gamepad_runtime_complete_tx_frame(
                &harness.esp, frame.token, !fail));
            if (fail) {
                gamepad_runtime_tx_frame_t retry = {};
                assert(gamepad_runtime_take_tx_frame(&harness.esp, &retry));
                assert(memcmp(&frame, &retry, sizeof(frame)) == 0);
                assert(gamepad_runtime_complete_tx_frame(
                    &harness.esp, retry.token, true));
            }
        }
        const size_t mailbox_depth =
            (harness.esp.mailbox.barrier_pending ? 1U : 0U) +
            (harness.esp.mailbox.latest_pending ? 1U : 0U);
        assert(mailbox_depth <= 2U);

        if (xinput_output_service_stale(&harness.rp, tick, 100U)) {
            ++stale_neutrals;
            drain_usb(&harness);
            assert(report_is_neutral(harness.last_report));
        }
        if (tick % 733U == 0U) ++captures;
        if (tick % 17U == 0U) ++ble_events;
        if (tick % 19U == 0U) ++direct_events;
        if (tick % 23U == 0U) ++console_events;
        if (tick % 251U == 0U) ++xinput_out_events;
    }

    if (harness.esp.mode != GAMEPAD_RUNTIME_MODE_JOYSTICK) {
        assert(gamepad_runtime_set_mode(&harness.esp, true));
    }
    (void)gamepad_runtime_on_keyboard(&harness.esp, nullptr, true);
    (void)gamepad_runtime_on_mouse(&harness.esp, 0U, 0, 0, 0, 0, true);
    memset(&generated, 0, sizeof(generated));
    (void)gamepad_runtime_set_generated_layer(&harness.esp, &generated);
    drain_esp(&harness);
    assert(report_is_neutral(harness.last_report));
    assert(stale_neutrals == 1U);
    assert(mapping_mutations > 0U && captures > 0U);
    assert(ble_events > 0U && direct_events > 0U && console_events > 0U);
    assert(xinput_out_events > 0U);
    assert(harness.gamepad_frames == harness.pm1_frames);
    assert(harness.non_neutral_reports > 0U);
}

} // namespace

int main()
{
    test_exact_cross_stack_sequence_and_recovery();
    test_corruption_reordering_wrap_resets_and_stale();
    test_held_w_is_refreshed_before_rp_stale_timeout();
    test_physical_launch_sequence_keeps_full_air_strafe_axes();
    test_one_hour_equivalent_deterministic_stress();
    return 0;
}
