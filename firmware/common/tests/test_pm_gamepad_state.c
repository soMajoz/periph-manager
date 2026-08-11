#include "pm_gamepad_state.h"

#include <assert.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static void test_xinput_layout_and_button_masks(void) {
    assert(sizeof(pm_gamepad_state_t) == 12U);
    assert(sizeof(pm_xinput_report_t) == 20U);
    assert(offsetof(pm_xinput_report_t, report_id) == 0U);
    assert(offsetof(pm_xinput_report_t, report_size) == 1U);
    assert(offsetof(pm_xinput_report_t, left_x) == 6U);
    assert(offsetof(pm_xinput_report_t, reserved) == 14U);

    assert(PM_GAMEPAD_B1_DPAD_UP == 0x01U);
    assert(PM_GAMEPAD_B1_DPAD_DOWN == 0x02U);
    assert(PM_GAMEPAD_B1_DPAD_LEFT == 0x04U);
    assert(PM_GAMEPAD_B1_DPAD_RIGHT == 0x08U);
    assert(PM_GAMEPAD_B1_START == 0x10U);
    assert(PM_GAMEPAD_B1_BACK == 0x20U);
    assert(PM_GAMEPAD_B1_LEFT_STICK == 0x40U);
    assert(PM_GAMEPAD_B1_RIGHT_STICK == 0x80U);
    assert(PM_GAMEPAD_B2_LEFT_BUMPER == 0x01U);
    assert(PM_GAMEPAD_B2_RIGHT_BUMPER == 0x02U);
    assert(PM_GAMEPAD_B2_GUIDE == 0x04U);
    assert(PM_GAMEPAD_B2_A == 0x10U);
    assert(PM_GAMEPAD_B2_B == 0x20U);
    assert(PM_GAMEPAD_B2_X == 0x40U);
    assert(PM_GAMEPAD_B2_Y == 0x80U);
}

static void test_neutral_serialization(void) {
    const pm_gamepad_state_t state = {0};
    const uint8_t expected[20] = {0x00U, 0x14U};
    pm_xinput_report_t report;

    assert(pm_gamepad_is_neutral(&state));
    pm_gamepad_to_xinput(&state, &report);
    assert(memcmp(&report, expected, sizeof(expected)) == 0);
}

static void test_axes_serialize_little_endian(void) {
    const pm_gamepad_state_t state = {
        .buttons1 = PM_GAMEPAD_B1_START,
        .buttons2 = PM_GAMEPAD_B2_A,
        .left_trigger = 0x11U,
        .right_trigger = 0x22U,
        .left_x = 0x1234,
        .left_y = -2,
        .right_x = INT16_MIN,
        .right_y = INT16_MAX,
    };
    const uint8_t expected[20] = {
        0x00U, 0x14U, 0x10U, 0x10U, 0x11U, 0x22U,
        0x34U, 0x12U, 0xFEU, 0xFFU, 0x00U, 0x80U,
        0xFFU, 0x7FU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
    };
    pm_xinput_report_t report;

    assert(!pm_gamepad_is_neutral(&state));
    pm_gamepad_to_xinput(&state, &report);
    assert(memcmp(&report, expected, sizeof(expected)) == 0);
}

static void test_saturating_add(void) {
    assert(pm_gamepad_saturating_add_i16(30000, 10000) == INT16_MAX);
    assert(pm_gamepad_saturating_add_i16(-30000, -10000) == INT16_MIN);
    assert(pm_gamepad_saturating_add_i16(1000, -250) == 750);
    assert(pm_gamepad_saturating_add_u8(250U, 20U) == UINT8_MAX);
    assert(pm_gamepad_saturating_add_u8(100U, 20U) == 120U);
}

static void test_radial_compose_clamps_without_float_or_axis_overflow(void) {
    int16_t x = 0;
    int16_t y = 0;

    pm_gamepad_radial_compose(INT16_MAX, INT16_MAX, 0, 0, 32767U, &x, &y);
    assert(x == 23169);
    assert(y == 23169);

    pm_gamepad_radial_compose(INT16_MAX, INT16_MAX, 0, 0, 24000U, &x, &y);
    assert(x == 16970);
    assert(y == 16970);

    pm_gamepad_radial_compose(10000, 0, -3000, 4000, 24000U, &x, &y);
    assert(x == 7000);
    assert(y == 4000);

    pm_gamepad_radial_compose(INT16_MAX, 0, INT16_MAX, 0, 32767U, &x, &y);
    assert(x == INT16_MAX);
    assert(y == 0);
}

static void test_radial_compose_never_exceeds_requested_circle(void) {
    static const int16_t samples[] = {
        INT16_MIN, -20000, -1, 0, 1, 20000, INT16_MAX,
    };
    static const uint16_t limits[] = {1U, 12000U, 24000U, 32767U};
    size_t px;
    size_t py;
    size_t ox;
    size_t oy;
    size_t limit_index;

    for (px = 0; px < sizeof(samples) / sizeof(samples[0]); ++px) {
        for (py = 0; py < sizeof(samples) / sizeof(samples[0]); ++py) {
            for (ox = 0; ox < sizeof(samples) / sizeof(samples[0]); ++ox) {
                for (oy = 0; oy < sizeof(samples) / sizeof(samples[0]); ++oy) {
                    for (limit_index = 0;
                         limit_index < sizeof(limits) / sizeof(limits[0]);
                         ++limit_index) {
                        const int64_t limit = limits[limit_index];
                        int16_t x = 0;
                        int16_t y = 0;

                        pm_gamepad_radial_compose(
                            samples[px], samples[py], samples[ox], samples[oy],
                            limits[limit_index], &x, &y);
                        assert((int64_t)x * x + (int64_t)y * y <=
                               limit * limit);
                    }
                }
            }
        }
    }
}

int main(void) {
    test_xinput_layout_and_button_masks();
    test_neutral_serialization();
    test_axes_serialize_little_endian();
    test_saturating_add();
    test_radial_compose_clamps_without_float_or_axis_overflow();
    test_radial_compose_never_exceeds_requested_circle();
    return 0;
}
