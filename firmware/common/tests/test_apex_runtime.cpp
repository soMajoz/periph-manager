#include "apex_runtime.hpp"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _MSC_VER
#undef assert
#define assert(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "assertion failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)
#endif

namespace {

constexpr uint8_t KEY_E = 0x08;
constexpr uint8_t KEY_W = 0x1A;
constexpr uint8_t KEY_C = 0x06;
constexpr uint8_t KEY_TAB = 0x2B;
constexpr uint8_t KEY_SPACE = 0x2C;
constexpr uint8_t MOD_LSHIFT = 0x02;
constexpr uint8_t MOUSE_LEFT = 0x01;

void expect_report(uint8_t modifiers, uint8_t first, uint8_t second = 0)
{
    uint8_t report[8] = {};
    assert(apex_runtime_take_keyboard_report(report));
    if (report[0] != modifiers || report[2] != first || report[3] != second) {
        fprintf(stderr, "report mismatch: got mod=%u first=%u second=%u; want mod=%u first=%u second=%u\n",
                report[0], report[2], report[3], modifiers, first, second);
        exit(1);
    }
    assert(report[0] == modifiers);
    assert(report[1] == 0);
    assert(report[2] == first);
    assert(report[3] == second);
    for (size_t index = 4; index < sizeof(report); ++index) assert(report[index] == 0);
}

void expect_no_report()
{
    uint8_t report[8] = {};
    assert(!apex_runtime_take_keyboard_report(report));
}

void tick_and_expect(int64_t now_us, uint8_t modifiers, uint8_t first,
                     uint8_t second = 0)
{
    apex_runtime_tick(now_us);
    expect_report(modifiers, first, second);
}

void reset_runtime_for_test()
{
    apex_runtime_reset();
    uint8_t release[8] = {};
    (void)apex_runtime_take_keyboard_report(release);
    ApexMouseOutput mouse_release = {};
    (void)apex_runtime_take_scheduled_mouse_output(INT64_MAX, &mouse_release);
}

void expect_mouse_report(int64_t now_us, int16_t x, int16_t y,
                         uint8_t generated_buttons)
{
    ApexMouseOutput output = {};
    assert(apex_runtime_take_scheduled_mouse_output(now_us, &output));
    assert(output.x == x);
    assert(output.y == y);
    assert(output.generated_buttons == generated_buttons);
}

void expect_no_mouse_report(int64_t now_us)
{
    ApexMouseOutput output = {};
    assert(!apex_runtime_take_scheduled_mouse_output(now_us, &output));
}

void physical_mouse(uint8_t buttons, int32_t x, int32_t y, int8_t wheel,
                    int64_t now_us, int16_t expected_overlay_x,
                    int16_t expected_overlay_y)
{
    int16_t overlay_x = 0;
    int16_t overlay_y = 0;
    apex_runtime_on_mouse_report(buttons, x, y, wheel, now_us,
                                 &overlay_x, &overlay_y);
    assert(overlay_x == expected_overlay_x);
    assert(overlay_y == expected_overlay_y);
}

void physical_mouse_joystick(uint8_t buttons, int32_t x, int32_t y,
                             int8_t wheel, int64_t now_us)
{
    int16_t overlay_x = 91;
    int16_t overlay_y = -73;
    apex_runtime_on_mouse_report(buttons, x, y, wheel, now_us,
                                 &overlay_x, &overlay_y, true);
    assert(overlay_x == 0);
    assert(overlay_y == 0);
}

void expect_gamepad_output(int64_t now_us, int16_t right_x, int16_t right_y,
                           uint32_t target_bits)
{
    ApexGamepadOutput output = {};
    assert(apex_runtime_take_gamepad_output(now_us, &output));
    assert(output.pending);
    assert(output.right_x == right_x);
    assert(output.right_y == right_y);
    assert(output.target_bits == target_bits);
}

void expect_no_gamepad_output(int64_t now_us)
{
    ApexGamepadOutput output = {};
    assert(!apex_runtime_take_gamepad_output(now_us, &output));
    assert(!output.pending);
}

void start_armor_at_30_ms(const char *resolution)
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(22, resolution));
    physical_mouse(0, 1, 0, 0, 0, 0, 0);
    apex_runtime_on_keyboard_binding(4, true, 1);
    apex_runtime_on_keyboard_binding(6, true, 19999);
    apex_runtime_on_keyboard_binding(6, false, 20000);
}

void test_repeated_e_runs_until_bind_release()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(1, true, 100);
    tick_and_expect(100, 0, KEY_E);

    apex_runtime_tick(4099);
    expect_no_report();
    tick_and_expect(4100, 0, 0);
    apex_runtime_tick(9099);
    expect_no_report();
    tick_and_expect(9100, 0, KEY_E);

    apex_runtime_on_keyboard_binding(1, false, 9200);
    expect_report(0, 0);
    apex_runtime_tick(20000);
    expect_no_report();
}

void test_movement_sequence_repeats_while_held()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(2, true, 0);
    tick_and_expect(0, 0, KEY_SPACE);
    tick_and_expect(4000, 0, 0);
    tick_and_expect(8000, MOD_LSHIFT, 0);
    tick_and_expect(12000, MOD_LSHIFT, KEY_W);
    tick_and_expect(16000, MOD_LSHIFT, 0);
    tick_and_expect(20000, MOD_LSHIFT, KEY_W);
    tick_and_expect(24000, MOD_LSHIFT, 0);
    tick_and_expect(28000, MOD_LSHIFT, KEY_W);
    tick_and_expect(32000, MOD_LSHIFT, 0);
    tick_and_expect(36000, 0, 0);
    tick_and_expect(40000, 0, KEY_SPACE);

    apex_runtime_on_keyboard_binding(2, false, 40100);
    expect_report(0, 0);
    apex_runtime_tick(50000);
    expect_no_report();
}

void test_superglide_orders_space_c_and_neutral()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(9, true, 100);
    tick_and_expect(100, 0, KEY_SPACE);
    tick_and_expect(4100, 0, KEY_SPACE, KEY_C);
    tick_and_expect(8100, 0, KEY_SPACE);
    tick_and_expect(12100, 0, 0);
    apex_runtime_tick(20000);
    expect_no_report();
}

void test_quick_rope_triggers_once_on_shift_e_press()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(5, true, 0);
    apex_runtime_on_keyboard_binding(6, true, 100);
    tick_and_expect(100, 0, KEY_SPACE);
    tick_and_expect(4100, 0, 0);
    tick_and_expect(8100, 0, KEY_SPACE);
    tick_and_expect(12100, 0, 0);
    tick_and_expect(16100, 0, KEY_SPACE);
    tick_and_expect(20100, 0, 0);

    apex_runtime_tick(30000);
    expect_no_report();
    apex_runtime_on_keyboard_binding(6, false, 30100);
    apex_runtime_tick(40000);
    expect_no_report();
}

void test_one_shot_preempts_and_held_action_resumes()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(1, true, 0);
    tick_and_expect(0, 0, KEY_E);

    apex_runtime_on_keyboard_binding(9, true, 100);
    expect_report(0, 0);
    apex_runtime_tick(4099);
    expect_no_report();
    tick_and_expect(4100, 0, KEY_SPACE);
    tick_and_expect(8100, 0, KEY_SPACE, KEY_C);
    tick_and_expect(12100, 0, KEY_SPACE);
    tick_and_expect(16100, 0, 0);
    tick_and_expect(20100, 0, KEY_E);
}

void test_context_reset_releases_generated_keys()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(1, true, 0);
    tick_and_expect(0, 0, KEY_E);
    apex_runtime_reset();
    expect_report(0, 0);

    ApexRuntimeSnapshot snapshot = {};
    assert(apex_runtime_take_runtime_change(&snapshot));
    assert(snapshot.phase == 0);
    assert(snapshot.keys_released);
}

void test_jitter_requires_master_toggle_lmb_and_rmb()
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    apex_runtime_on_keyboard_binding(3, true, 0);
    physical_mouse(3, 0, 0, 0, 0, 0, 0);

    apex_runtime_on_keyboard_binding(3, true, 1);
    physical_mouse(1, 0, 0, 0, 1, 0, 0);
    physical_mouse(2, 0, 0, 0, 2, 0, 0);
    physical_mouse(3, 0, 0, 0, 3, 0, 1);
}

void test_jitter_merges_bounded_outward_return_deltas()
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    physical_mouse(3, 0, 0, 0, 0, 0, 1);
    physical_mouse(3, 0, 0, 0, 999, 0, 0);
    physical_mouse(3, 0, 0, 0, 1000, -3, 3);
    physical_mouse(3, 0, 0, 0, 1999, 0, 0);
    physical_mouse(3, 0, 0, 0, 2000, 3, -3);
    expect_no_mouse_report(2000);
}

void test_jitter_scheduler_continues_when_stationary_mouse_stops_reporting()
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));

    // Corsair Sabre Pro reports the LMB+RMB edge, then can NAK while the
    // sensor is stationary. The first jitter delta rides that physical
    // report; later deltas must still follow wall-clock deadlines.
    physical_mouse(3, 0, 0, 0, 0, 0, 1);
    expect_no_mouse_report(1999);
    expect_mouse_report(2000, -3, 3, 0);
    expect_mouse_report(3000, 3, -3, 0);
}

void test_1000_physical_reports_never_create_1001_jitter_reports()
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    ApexRuntimeSnapshot snapshot = {};
    assert(apex_runtime_take_runtime_change(&snapshot));

    physical_mouse(3, 1, -1, 0, 0, 0, 1);
    assert(apex_runtime_take_runtime_change(&snapshot));
    for (int64_t index = 1; index < 1000; ++index) {
        int16_t overlay_x = 0;
        int16_t overlay_y = 0;
        apex_runtime_on_mouse_report(3, 1, -1, 0, index * 1000,
                                     &overlay_x, &overlay_y);
        expect_no_mouse_report(index * 1000);
        assert(!apex_runtime_has_runtime_change());
    }
}

void test_armor_requires_real_elapsed_idle_window()
{
    reset_runtime_for_test();
    physical_mouse(0, 1, 0, 0, 0, 0, 0);
    apex_runtime_on_keyboard_binding(4, true, 1);
    apex_runtime_on_keyboard_binding(6, true, 19000);
    apex_runtime_on_keyboard_binding(6, false, 19999);
    expect_no_mouse_report(50000);

    apex_runtime_on_keyboard_binding(6, true, 19999);
    apex_runtime_on_keyboard_binding(6, false, 20000);
    expect_no_mouse_report(29999);
    expect_mouse_report(30000, -580, 14, 0);
}

void test_armor_1080p_emits_four_moves_clicks_and_tab()
{
    start_armor_at_30_ms("1920x1080");
    expect_mouse_report(30000, -580, 14, 0);
    expect_mouse_report(43000, 0, 0, MOUSE_LEFT);
    expect_mouse_report(57000, 0, 0, 0);
    expect_mouse_report(72000, 0, 58, 0);
    expect_mouse_report(88000, 0, 0, MOUSE_LEFT);
    expect_mouse_report(101000, 0, 0, 0);
    expect_mouse_report(115000, 0, 108, 0);
    expect_mouse_report(130000, 0, 0, MOUSE_LEFT);
    expect_mouse_report(146000, 0, 0, 0);
    expect_mouse_report(159000, 0, 102, 0);
    expect_mouse_report(173000, 0, 0, MOUSE_LEFT);
    expect_mouse_report(188000, 0, 0, 0);

    tick_and_expect(188000, 0, KEY_TAB);
    tick_and_expect(192000, 0, 0);
    expect_no_mouse_report(300000);
}

void test_armor_1440p_scales_each_move_by_four_thirds()
{
    start_armor_at_30_ms("2560x1440");
    expect_mouse_report(30000, -773, 19, 0);
    expect_mouse_report(43000, 0, 0, MOUSE_LEFT);
    expect_mouse_report(57000, 0, 0, 0);
    expect_mouse_report(72000, 0, 77, 0);
    expect_mouse_report(88000, 0, 0, MOUSE_LEFT);
    expect_mouse_report(101000, 0, 0, 0);
    expect_mouse_report(115000, 0, 144, 0);
    expect_mouse_report(130000, 0, 0, MOUSE_LEFT);
    expect_mouse_report(146000, 0, 0, 0);
    expect_mouse_report(159000, 0, 136, 0);
}

void test_physical_motion_cancels_armor_and_releases_click()
{
    start_armor_at_30_ms("1920x1080");
    expect_mouse_report(30000, -580, 14, 0);
    expect_mouse_report(43000, 0, 0, MOUSE_LEFT);

    physical_mouse(0, 2, 0, 0, 44000, 0, 0);
    expect_mouse_report(44000, 0, 0, 0);
    expect_no_mouse_report(300000);
    apex_runtime_tick(300000);
    expect_no_report();
}

void test_armor_suppresses_jitter_overlay()
{
    start_armor_at_30_ms("1920x1080");
    assert(apex_runtime_apply_parameter(7, "1"));
    physical_mouse(3, 0, 0, 0, 25000, 0, 0);
    expect_mouse_report(30000, -580, 14, 0);
}

void test_reset_releases_generated_mouse_button()
{
    start_armor_at_30_ms("1920x1080");
    expect_mouse_report(30000, -580, 14, 0);
    expect_mouse_report(43000, 0, 0, MOUSE_LEFT);
    apex_runtime_reset();
    expect_mouse_report(43000, 0, 0, 0);
}

void test_disconnect_cancel_releases_generated_keyboard_state()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(1, true, 0);
    tick_and_expect(0, 0, KEY_E);
    apex_runtime_cancel_generated_output(1);
    expect_report(0, 0);
    apex_runtime_tick(10000);
    expect_no_report();
}

void test_joystick_jitter_has_frame_dwell_and_gate_release()
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    assert(apex_runtime_apply_parameter(27, "radial_stick"));

    physical_mouse_joystick(3, 4, -2, 0, 0);
    // Each radial direction survives five 4 ms controller frames so Apex
    // observes it. Its exact inverse then closes the pair at the original
    // center before another point in the circle is selected.
    constexpr int64_t kHalfCycleUs = 20000;
    ApexGamepadOutput outward = {};
    ApexGamepadOutput returning = {};
    assert(apex_runtime_take_gamepad_output(0, &outward));
    assert(outward.pending);
    assert(outward.right_x != 0 || outward.right_y != 0);
    expect_no_gamepad_output(kHalfCycleUs - 1);
    assert(apex_runtime_take_gamepad_output(kHalfCycleUs, &returning));
    assert(returning.pending);
    assert(returning.right_x == -outward.right_x);
    assert(returning.right_y == -outward.right_y);
    expect_no_gamepad_output(kHalfCycleUs * 2 - 1);

    // Releasing either gate button must publish the physical-only state by
    // clearing the generated right-stick overlay exactly once.
    constexpr int64_t kReleaseUs = kHalfCycleUs * 2 + 1;
    physical_mouse_joystick(1, 9, 7, 0, kReleaseUs);
    expect_gamepad_output(kReleaseUs, 0, 0, 0);
    expect_no_gamepad_output(kReleaseUs + kHalfCycleUs);
}

void test_joystick_jitter_long_hold_never_accumulates_center_drift()
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    assert(apex_runtime_apply_parameter(27, "radial_stick"));
    physical_mouse_joystick(3, 0, 0, 0, 0);

    constexpr size_t kPairs = 1000;
    uint8_t visited_quadrants = 0;
    for (size_t pair = 0; pair < kPairs; ++pair) {
        const int64_t outward_us = static_cast<int64_t>(pair) * 40000;
        ApexGamepadOutput outward = {};
        ApexGamepadOutput returning = {};
        assert(apex_runtime_take_gamepad_output(outward_us, &outward));
        assert(outward.pending);
        assert(outward.right_x != 0 || outward.right_y != 0);
        const int64_t radius_squared =
            static_cast<int64_t>(outward.right_x) * outward.right_x +
            static_cast<int64_t>(outward.right_y) * outward.right_y;
        assert(radius_squared >= 4000LL * 4000LL);
        assert(radius_squared <= 8200LL * 8200LL);
        const uint8_t quadrant = static_cast<uint8_t>(
            (outward.right_x >= 0 ? 1U : 0U) |
            (outward.right_y >= 0 ? 2U : 0U));
        visited_quadrants |= static_cast<uint8_t>(1U << quadrant);
        expect_no_gamepad_output(outward_us + 19999);

        assert(apex_runtime_take_gamepad_output(
            outward_us + 20000, &returning));
        assert(returning.pending);
        assert(returning.right_x == -outward.right_x);
        assert(returning.right_y == -outward.right_y);
        expect_no_gamepad_output(outward_us + 39999);
    }
    assert(visited_quadrants == 0x0FU);

    physical_mouse_joystick(1, 0, 0, 0,
                            static_cast<int64_t>(kPairs) * 40000);
    expect_gamepad_output(static_cast<int64_t>(kPairs) * 40000,
                          0, 0, 0);
}

void test_joystick_jitter_tuning_applies_live_and_leaves_mouse_pattern_alone()
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    assert(apex_runtime_apply_parameter(27, "radial_stick"));
    assert(!apex_runtime_apply_parameter(23, "255"));
    assert(!apex_runtime_apply_parameter(23, "16385"));
    assert(!apex_runtime_apply_parameter(24, "3"));
    assert(!apex_runtime_apply_parameter(24, "81"));
    assert(!apex_runtime_apply_parameter(25, "4"));
    assert(!apex_runtime_apply_parameter(25, "101"));
    assert(!apex_runtime_apply_parameter(26, "-1"));
    assert(!apex_runtime_apply_parameter(26, "96"));
    assert(apex_runtime_apply_parameter(23, "4096"));
    assert(apex_runtime_apply_parameter(24, "12"));
    assert(apex_runtime_apply_parameter(25, "50"));
    assert(apex_runtime_apply_parameter(26, "90"));

    physical_mouse_joystick(3, 0, 0, 0, 0);
    ApexGamepadOutput outward = {};
    assert(apex_runtime_take_gamepad_output(0, &outward));
    const int64_t radius_squared =
        static_cast<int64_t>(outward.right_x) * outward.right_x +
        static_cast<int64_t>(outward.right_y) * outward.right_y;
    assert(radius_squared >= 1800LL * 1800LL);
    assert(radius_squared <= 2060LL * 2060LL);
    expect_no_gamepad_output(11999);
    ApexGamepadOutput returning = {};
    assert(apex_runtime_take_gamepad_output(12000, &returning));
    assert(returning.right_x == -outward.right_x);
    assert(returning.right_y == -outward.right_y);

    // Switching back to Mouse mode resets the generated stick layer. The
    // Mouse-mode one-count settling move and 3-count diagonal pattern remain
    // byte-for-byte unchanged by the controller tuning fields.
    physical_mouse(0, 0, 0, 0, 12001, 0, 0);
    physical_mouse(3, 0, 0, 0, 12002, 0, 1);
    physical_mouse(3, 0, 0, 0, 13002, -3, 3);
}

void test_joystick_hid_mouse_is_controller_frame_synchronized_without_stick_overlay()
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    assert(apex_runtime_apply_parameter(27, "hid_mouse"));
    assert(apex_runtime_apply_parameter(28, "7"));
    assert(apex_runtime_apply_parameter(29, "1"));
    assert(apex_runtime_apply_parameter(30, "100"));
    physical_mouse_joystick(3, 0, 0, 0, 0);

    // Gamepad HID movement is a controller-frame state experiment: every
    // direction and its exact inverse occupy one complete 4 ms frame. There
    // is no variable post-pair gap which could leave one direction active
    // longer if Apex interprets mixed HID motion as controller look state.
    expect_no_gamepad_output(0);
    expect_mouse_report(0, -7, 7, 0);
    expect_no_mouse_report(3999);
    expect_mouse_report(4000, 7, -7, 0);
    expect_no_mouse_report(7999);
    expect_mouse_report(8000, -7, 7, 0);
    expect_no_gamepad_output(8000);

    // Dwell and rate are real scheduler inputs. Two dwell frames at 150%
    // round up to three complete controller frames (12 ms) per direction.
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    assert(apex_runtime_apply_parameter(27, "hid_mouse"));
    assert(apex_runtime_apply_parameter(28, "2"));
    assert(apex_runtime_apply_parameter(29, "2"));
    assert(apex_runtime_apply_parameter(30, "150"));
    physical_mouse_joystick(3, 0, 0, 0, 0);
    expect_mouse_report(0, -2, 2, 0);
    expect_no_mouse_report(11999);
    expect_mouse_report(12000, 2, -2, 0);

    // The same controller-only fields never alter the proven Mouse-mode
    // scheduler or its initial settling count.
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    assert(apex_runtime_apply_parameter(28, "40"));
    assert(apex_runtime_apply_parameter(29, "10"));
    assert(apex_runtime_apply_parameter(30, "400"));
    physical_mouse(3, 0, 0, 0, 0, 0, 1);
    physical_mouse(3, 0, 0, 0, 1000, -3, 3);
}

void test_joystick_hid_mouse_pattern_does_not_add_release_compensation()
{
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    assert(apex_runtime_apply_parameter(27, "hid_mouse"));
    assert(apex_runtime_apply_parameter(28, "4"));
    assert(apex_runtime_apply_parameter(29, "1"));
    assert(apex_runtime_apply_parameter(30, "100"));
    physical_mouse_joystick(3, 0, 0, 0, 0);

    int64_t generated_center_x = 0;
    int64_t generated_center_y = 0;
    size_t reports = 0;
    int64_t now_us = 0;
    while (reports < 600) {
        ApexMouseOutput output = {};
        if (apex_runtime_take_scheduled_mouse_output(now_us, &output)) {
            generated_center_x += output.x;
            generated_center_y += output.y;
            ++reports;
            if ((reports & 1U) == 0U) {
                // Every controller-frame direction is followed by its exact
                // inverse. Hundreds of completed cycles must retain center.
                assert(generated_center_x == 0);
                assert(generated_center_y == 0);
            } else {
                assert(generated_center_x == -4);
                assert(generated_center_y == 4);
            }
        }
        now_us += 1000;
        assert(now_us < 5000000);
    }
    assert(generated_center_x == 0);
    assert(generated_center_y == 0);

    // A zero-delta HID state clears Apex's possible mixed-input state without
    // moving the camera or cancelling any simultaneous physical aim.
    physical_mouse_joystick(1, 0, 0, 0, now_us);
    expect_mouse_report(now_us, 0, 0, 0);
    assert(generated_center_x == 0);
    assert(generated_center_y == 0);
    expect_no_mouse_report(now_us + 10000);
    expect_no_gamepad_output(now_us + 10000);

    // Closing the gate between halves emits neutral, never a synthetic inverse
    // that could cancel simultaneous physical aim.
    reset_runtime_for_test();
    assert(apex_runtime_apply_parameter(7, "1"));
    assert(apex_runtime_apply_parameter(27, "hid_mouse"));
    physical_mouse_joystick(3, 0, 0, 0, 0);
    expect_mouse_report(0, -4, 4, 0);
    physical_mouse_joystick(1, 0, 0, 0, 500);
    expect_mouse_report(500, 0, 0, 0);
    expect_no_mouse_report(1000);
    expect_no_gamepad_output(1000);
}

void test_joystick_hid_mouse_pattern_parameter_validation()
{
    reset_runtime_for_test();
    assert(!apex_runtime_apply_parameter(27, "unknown"));
    assert(apex_runtime_apply_parameter(27, "hid_mouse"));
    // Preserve existing controller storage while migrating the UI label.
    assert(apex_runtime_apply_parameter(27, "steam_mouse"));
    assert(apex_runtime_apply_parameter(27, "radial_stick"));
    assert(!apex_runtime_apply_parameter(28, "0"));
    assert(!apex_runtime_apply_parameter(28, "41"));
    assert(apex_runtime_apply_parameter(28, "40"));
    assert(!apex_runtime_apply_parameter(29, "0"));
    assert(!apex_runtime_apply_parameter(29, "11"));
    assert(apex_runtime_apply_parameter(29, "10"));
    assert(!apex_runtime_apply_parameter(30, "49"));
    assert(!apex_runtime_apply_parameter(30, "401"));
    assert(apex_runtime_apply_parameter(30, "50"));
}

void test_joystick_keyboard_edges_expose_mapped_target_bits()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(1, true, 0);
    apex_runtime_tick(0);
    expect_gamepad_output(0, 0, 0, APEX_GAMEPAD_TARGET_E);
    expect_no_gamepad_output(3999);
    apex_runtime_tick(4000);
    expect_gamepad_output(4000, 0, 0, 0);

    apex_runtime_on_keyboard_binding(1, false, 4001);
    ApexGamepadOutput redundant = {};
    (void)apex_runtime_take_gamepad_output(4001, &redundant);

    apex_runtime_on_keyboard_binding(9, true, 5000);
    apex_runtime_tick(5000);
    expect_gamepad_output(5000, 0, 0, APEX_GAMEPAD_TARGET_SPACE);
    apex_runtime_tick(9000);
    expect_gamepad_output(9000, 0, 0,
                          APEX_GAMEPAD_TARGET_SPACE |
                              APEX_GAMEPAD_TARGET_CROUCH);
    apex_runtime_tick(13000);
    expect_gamepad_output(13000, 0, 0, APEX_GAMEPAD_TARGET_SPACE);
    apex_runtime_tick(17000);
    expect_gamepad_output(17000, 0, 0, 0);
}

void test_joystick_cancel_and_reset_publish_neutral_generated_layer()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(2, true, 0);
    apex_runtime_tick(0);
    expect_gamepad_output(0, 0, 0, APEX_GAMEPAD_TARGET_SPACE);

    apex_runtime_cancel_generated_output(1);
    expect_gamepad_output(1, 0, 0, 0);
    expect_no_gamepad_output(2);

    apex_runtime_on_keyboard_binding(1, true, 10);
    apex_runtime_tick(10);
    expect_gamepad_output(10, 0, 0, APEX_GAMEPAD_TARGET_E);
    apex_runtime_reset();
    expect_gamepad_output(11, 0, 0, 0);
}

void test_joystick_mode_does_not_start_mouse_only_armor_sequence()
{
    reset_runtime_for_test();
    apex_runtime_set_joystick_output(true, 0);
    physical_mouse_joystick(0, 1, 0, 0, 0);
    apex_runtime_on_keyboard_binding(4, true, 1);
    apex_runtime_on_keyboard_binding(6, true, 19999);
    apex_runtime_on_keyboard_binding(6, false, 20000);
    expect_no_mouse_report(30000);

    ApexRuntimeSnapshot snapshot = {};
    assert(apex_runtime_take_runtime_change(&snapshot));
    assert(snapshot.phase != 5);
}

} // namespace

int main()
{
    test_repeated_e_runs_until_bind_release();
    test_movement_sequence_repeats_while_held();
    test_superglide_orders_space_c_and_neutral();
    test_quick_rope_triggers_once_on_shift_e_press();
    test_one_shot_preempts_and_held_action_resumes();
    test_context_reset_releases_generated_keys();
    test_jitter_requires_master_toggle_lmb_and_rmb();
    test_jitter_merges_bounded_outward_return_deltas();
    test_jitter_scheduler_continues_when_stationary_mouse_stops_reporting();
    test_1000_physical_reports_never_create_1001_jitter_reports();
    test_armor_requires_real_elapsed_idle_window();
    test_armor_1080p_emits_four_moves_clicks_and_tab();
    test_armor_1440p_scales_each_move_by_four_thirds();
    test_physical_motion_cancels_armor_and_releases_click();
    test_armor_suppresses_jitter_overlay();
    test_reset_releases_generated_mouse_button();
    test_disconnect_cancel_releases_generated_keyboard_state();
    test_joystick_jitter_has_frame_dwell_and_gate_release();
    test_joystick_jitter_long_hold_never_accumulates_center_drift();
    test_joystick_jitter_tuning_applies_live_and_leaves_mouse_pattern_alone();
    test_joystick_hid_mouse_is_controller_frame_synchronized_without_stick_overlay();
    test_joystick_hid_mouse_pattern_does_not_add_release_compensation();
    test_joystick_hid_mouse_pattern_parameter_validation();
    test_joystick_keyboard_edges_expose_mapped_target_bits();
    test_joystick_cancel_and_reset_publish_neutral_generated_layer();
    test_joystick_mode_does_not_start_mouse_only_armor_sequence();
    return 0;
}
