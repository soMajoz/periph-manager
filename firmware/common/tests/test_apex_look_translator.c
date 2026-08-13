#include "apex_look_translator.h"
#include "pm_gamepad_mapping.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <limits.h>
#include <stdint.h>

static int64_t stick_area(int16_t value) {
    return (int64_t)value * APEX_LOOK_FRAME_MS;
}

static void start_clock(apex_look_translator_t *translator) {
    int16_t x = 0;
    int16_t y = 0;
    assert(!apex_look_translator_service(
        translator, 100U, 1280U, &x, &y));
}

static void test_one_count_uses_native_apex_sensitivity(void) {
    apex_look_translator_t translator;
    int16_t x = 0;
    int16_t y = 0;

    apex_look_translator_init(&translator);
    start_clock(&translator);
    apex_look_translator_add(&translator, 1, 0);
    assert(apex_look_translator_service(
        &translator, 104U, 1280U, &x, &y));
    /* Apex native sensitivity 5 means 0.11 degrees/count.  Over a 4 ms
     * controller frame at 500 deg/s this is about 5.5% right-stick. */
    assert(x >= 1700 && x <= 1850);
    assert(y == 0);
}

static void test_total_motion_is_independent_of_report_bursting(void) {
    apex_look_translator_t burst;
    apex_look_translator_t spread;
    int16_t x = 0;
    int16_t y = 0;
    int64_t burst_area;
    int64_t spread_area = 0;

    apex_look_translator_init(&burst);
    start_clock(&burst);
    apex_look_translator_add(&burst, 4, 0);
    assert(apex_look_translator_service(&burst, 104U, 1280U, &x, &y));
    burst_area = stick_area(x);

    apex_look_translator_init(&spread);
    start_clock(&spread);
    for (uint32_t now = 104U; now <= 116U; now += APEX_LOOK_FRAME_MS) {
        apex_look_translator_add(&spread, 1, 0);
        assert(apex_look_translator_service(&spread, now, 1280U, &x, &y));
        spread_area += stick_area(x);
    }
    assert(burst_area - spread_area >= -8);
    assert(burst_area - spread_area <= 8);
}

static void test_residue_preserves_sub_stick_precision(void) {
    apex_look_translator_t translator;
    int16_t x = 0;
    int16_t y = 0;
    int64_t area = 0;

    apex_look_translator_init(&translator);
    start_clock(&translator);
    for (uint32_t now = 104U; now <= 500U; now += APEX_LOOK_FRAME_MS) {
        apex_look_translator_add(&translator, 1, 0);
        assert(apex_look_translator_service(
            &translator, now, PM_GAMEPAD_SENSITIVITY_MIN, &x, &y));
        area += stick_area(x);
    }
    assert(area > 0);
    assert(translator.residue_x_q8_mdeg != 0);
}

static void test_idle_releases_on_the_next_frame(void) {
    apex_look_translator_t translator;
    int16_t x = 0;
    int16_t y = 0;

    apex_look_translator_init(&translator);
    start_clock(&translator);
    apex_look_translator_add(&translator, 3, -2);
    assert(apex_look_translator_service(&translator, 104U, 1280U, &x, &y));
    assert(x > 0 && y > 0);
    assert(apex_look_translator_service(&translator, 108U, 1280U, &x, &y));
    assert(x == 0 && y == 0);
}

static void test_direction_reversal_does_not_keep_old_motion(void) {
    apex_look_translator_t translator;
    int16_t x = 0;
    int16_t y = 0;

    apex_look_translator_init(&translator);
    start_clock(&translator);
    apex_look_translator_add(&translator, 3, 0);
    assert(apex_look_translator_service(&translator, 104U, 1280U, &x, &y));
    assert(x > 0);
    apex_look_translator_add(&translator, -3, 0);
    assert(apex_look_translator_service(&translator, 108U, 1280U, &x, &y));
    assert(x < 0);
}

static void test_turn_cap_drops_overflow_instead_of_creating_tail(void) {
    apex_look_translator_t translator;
    int16_t x = 0;
    int16_t y = 0;

    apex_look_translator_init(&translator);
    start_clock(&translator);
    apex_look_translator_add(&translator, INT32_MAX, 0);
    assert(apex_look_translator_service(
        &translator, 104U, PM_GAMEPAD_SENSITIVITY_MAX, &x, &y));
    assert(x == INT16_MAX);
    assert(apex_look_translator_service(&translator, 108U, 1280U, &x, &y));
    assert(x == 0 && y == 0);
}

static void test_diagonal_output_stays_inside_the_stick_circle(void) {
    apex_look_translator_t translator;
    int16_t x = 0;
    int16_t y = 0;
    int64_t squared;

    apex_look_translator_init(&translator);
    start_clock(&translator);
    apex_look_translator_add(&translator, 100, -100);
    assert(apex_look_translator_service(&translator, 104U, 1280U, &x, &y));
    assert(x > 0 && y > 0);
    assert(x - y >= -1 && x - y <= 1);
    squared = (int64_t)x * x + (int64_t)y * y;
    assert(squared <= (int64_t)INT16_MAX * INT16_MAX);
}

static void test_generated_mouse_pulses_preserve_relative_distance(void) {
    int16_t outward_x = 0;
    int16_t outward_y = 0;
    int16_t inverse_x = 0;
    int16_t inverse_y = 0;
    int64_t area_x;
    int64_t area_y;

    assert(apex_look_delta_to_stick(
        -3, 3, 1000U, 1280U, &outward_x, &outward_y));
    assert(apex_look_delta_to_stick(
        3, -3, 3000U, 1280U, &inverse_x, &inverse_y));
    assert(outward_x < 0 && outward_y < 0);
    assert(inverse_x > 0 && inverse_y > 0);
    /* A longer-held inverse uses proportionally less stick. Integrated
     * controller motion therefore matches the two relative mouse deltas. */
    area_x = (int64_t)outward_x * 1000 + (int64_t)inverse_x * 3000;
    area_y = (int64_t)outward_y * 1000 + (int64_t)inverse_y * 3000;
    assert(area_x >= -4000 && area_x <= 4000);
    assert(area_y >= -4000 && area_y <= 4000);
}

int main(void) {
    test_one_count_uses_native_apex_sensitivity();
    test_total_motion_is_independent_of_report_bursting();
    test_residue_preserves_sub_stick_precision();
    test_idle_releases_on_the_next_frame();
    test_direction_reversal_does_not_keep_old_motion();
    test_turn_cap_drops_overflow_instead_of_creating_tail();
    test_diagonal_output_stays_inside_the_stick_circle();
    test_generated_mouse_pulses_preserve_relative_distance();
    return 0;
}
