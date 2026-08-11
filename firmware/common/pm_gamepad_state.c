#include "pm_gamepad_state.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    PM_XINPUT_REPORT_ID = 0,
    PM_XINPUT_REPORT_SIZE = 20,
};

_Static_assert(sizeof(pm_gamepad_state_t) == 12U,
               "canonical gamepad state must remain 12 bytes");
_Static_assert(sizeof(pm_xinput_report_t) == PM_XINPUT_REPORT_SIZE,
               "XInput report must remain 20 bytes");

static void write_i16_le(uint8_t *destination, int16_t value) {
    const uint16_t encoded = (uint16_t)value;
    destination[0] = (uint8_t)(encoded & 0xFFU);
    destination[1] = (uint8_t)(encoded >> 8U);
}

static uint64_t integer_sqrt(uint64_t value) {
    uint64_t result = 0U;
    uint64_t bit = UINT64_C(1) << 62U;

    while (bit > value) {
        bit >>= 2U;
    }
    while (bit != 0U) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1U) + bit;
        } else {
            result >>= 1U;
        }
        bit >>= 2U;
    }
    return result;
}

static int16_t clamp_i32_to_i16(int32_t value) {
    if (value > INT16_MAX) {
        return INT16_MAX;
    }
    if (value < INT16_MIN) {
        return INT16_MIN;
    }
    return (int16_t)value;
}

bool pm_gamepad_is_neutral(const pm_gamepad_state_t *state) {
    static const pm_gamepad_state_t neutral = {0};
    return state != NULL && memcmp(state, &neutral, sizeof(neutral)) == 0;
}

void pm_gamepad_to_xinput(const pm_gamepad_state_t *state,
                          pm_xinput_report_t *report) {
    uint8_t *bytes;

    if (state == NULL || report == NULL) {
        return;
    }
    memset(report, 0, sizeof(*report));
    bytes = (uint8_t *)report;
    bytes[0] = PM_XINPUT_REPORT_ID;
    bytes[1] = PM_XINPUT_REPORT_SIZE;
    bytes[2] = state->buttons1;
    bytes[3] = state->buttons2;
    bytes[4] = state->left_trigger;
    bytes[5] = state->right_trigger;
    write_i16_le(&bytes[6], state->left_x);
    write_i16_le(&bytes[8], state->left_y);
    write_i16_le(&bytes[10], state->right_x);
    write_i16_le(&bytes[12], state->right_y);
}

int16_t pm_gamepad_saturating_add_i16(int16_t left, int16_t right) {
    return clamp_i32_to_i16((int32_t)left + (int32_t)right);
}

uint8_t pm_gamepad_saturating_add_u8(uint8_t left, uint8_t right) {
    const uint16_t sum = (uint16_t)left + (uint16_t)right;
    return sum > UINT8_MAX ? UINT8_MAX : (uint8_t)sum;
}

void pm_gamepad_radial_compose(int16_t physical_x,
                               int16_t physical_y,
                               int16_t overlay_x,
                               int16_t overlay_y,
                               uint16_t radial_max,
                               int16_t *out_x,
                               int16_t *out_y) {
    const int32_t sum_x = (int32_t)physical_x + (int32_t)overlay_x;
    const int32_t sum_y = (int32_t)physical_y + (int32_t)overlay_y;
    const uint32_t limit = radial_max > (uint16_t)INT16_MAX
                               ? (uint32_t)INT16_MAX
                               : (uint32_t)radial_max;
    const uint64_t magnitude_squared =
        (uint64_t)((int64_t)sum_x * sum_x) +
        (uint64_t)((int64_t)sum_y * sum_y);
    const uint64_t limit_squared = (uint64_t)limit * limit;
    int32_t scaled_x;
    int32_t scaled_y;

    if (out_x == NULL || out_y == NULL) {
        return;
    }
    if (limit == 0U) {
        *out_x = 0;
        *out_y = 0;
        return;
    }
    if (magnitude_squared <= limit_squared) {
        *out_x = clamp_i32_to_i16(sum_x);
        *out_y = clamp_i32_to_i16(sum_y);
        return;
    }

    {
        const uint64_t magnitude = integer_sqrt(magnitude_squared);
        scaled_x = (int32_t)(((int64_t)sum_x * (int64_t)limit) /
                             (int64_t)magnitude);
        scaled_y = (int32_t)(((int64_t)sum_y * (int64_t)limit) /
                             (int64_t)magnitude);
    }

    /* Floor sqrt can leave the rounded vector one unit outside the circle. */
    {
        const uint64_t scaled_squared =
            (uint64_t)((int64_t)scaled_x * scaled_x) +
            (uint64_t)((int64_t)scaled_y * scaled_y);
        if (scaled_squared > limit_squared) {
            uint64_t scaled_magnitude = integer_sqrt(scaled_squared);
            if (scaled_magnitude * scaled_magnitude < scaled_squared) {
                ++scaled_magnitude;
            }
            scaled_x = (int32_t)(((int64_t)scaled_x * (int64_t)limit) /
                                 (int64_t)scaled_magnitude);
            scaled_y = (int32_t)(((int64_t)scaled_y * (int64_t)limit) /
                                 (int64_t)scaled_magnitude);
        }
    }

    *out_x = clamp_i32_to_i16(scaled_x);
    *out_y = clamp_i32_to_i16(scaled_y);
}
