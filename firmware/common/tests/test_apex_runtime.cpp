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
    return 0;
}
