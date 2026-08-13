#include "apex_look_translator.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    APEX_ALC_MAX_SPEED_MDEG_S = 500000,
    /* Apex ALC outer threshold 1% reaches maximum turn speed just before the
     * physical end stop.  The final point is retained for radial clamping. */
    APEX_ALC_MAX_SPEED_STICK = 32439,
    APEX_MOUSE_MDEG_PER_COUNT_AT_SENS_1 = 22,
    APEX_LOOK_FRAME_US = APEX_LOOK_FRAME_MS * 1000,
    APEX_RESIDUE_LIMIT_Q8_MDEG = 64,
    APEX_GENERATED_MOUSE_DELTA_MAX = 127,
    /* 500000 mdeg/s * 4 ms * 256 Q8 = 512000. */
    APEX_MAX_FRAME_MOTION_Q8_MDEG = 512000,
};

typedef struct {
    uint16_t stick;
    uint32_t speed_mdeg_s;
} apex_look_lut_point_t;

/* Calibration-ready representation of the fixed Apex profile:
 * ALC enabled, deadzone 0%, outer threshold 1%, response curve 0,
 * yaw/pitch 500, every extra-yaw/ramp field 0.  Replacing these measured
 * points later does not change the real-time translator or wire protocol. */
static const apex_look_lut_point_t APEX_LINEAR_ALC_LUT[] = {
    {0U, 0U},
    {4055U, 62500U},
    {8110U, 125000U},
    {12165U, 187500U},
    {16220U, 250000U},
    {20274U, 312500U},
    {24329U, 375000U},
    {28384U, 437500U},
    {APEX_ALC_MAX_SPEED_STICK, APEX_ALC_MAX_SPEED_MDEG_S},
};

static int32_t saturating_add_i32(int32_t current, int32_t delta) {
    const int64_t sum = (int64_t)current + delta;
    /* One 4 ms frame cannot use motion beyond the game's turn cap. Keeping a
     * HID-sized accumulator also bounds all following fixed-point products. */
    if (sum > INT16_MAX) return INT16_MAX;
    if (sum < INT16_MIN) return INT16_MIN;
    return (int32_t)sum;
}

static uint64_t integer_sqrt_u64(uint64_t value) {
    uint64_t result = 0U;
    uint64_t bit = UINT64_C(1) << 62U;

    while (bit > value) bit >>= 2U;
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

static int64_t clamp_i64(int64_t value, int64_t minimum,
                         int64_t maximum) {
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

static uint32_t inverse_speed_lut(uint32_t speed_mdeg_s) {
    size_t index;

    if (speed_mdeg_s >= APEX_ALC_MAX_SPEED_MDEG_S) {
        return APEX_ALC_MAX_SPEED_STICK;
    }
    for (index = 1U;
         index < sizeof(APEX_LINEAR_ALC_LUT) /
                     sizeof(APEX_LINEAR_ALC_LUT[0]);
         ++index) {
        const apex_look_lut_point_t upper = APEX_LINEAR_ALC_LUT[index];
        const apex_look_lut_point_t lower = APEX_LINEAR_ALC_LUT[index - 1U];
        if (speed_mdeg_s <= upper.speed_mdeg_s) {
            const uint32_t speed_span =
                upper.speed_mdeg_s - lower.speed_mdeg_s;
            const uint32_t stick_span = upper.stick - lower.stick;
            return lower.stick + (uint32_t)(
                ((uint64_t)(speed_mdeg_s - lower.speed_mdeg_s) *
                 stick_span + speed_span / 2U) / speed_span);
        }
    }
    return APEX_ALC_MAX_SPEED_STICK;
}

static uint32_t forward_speed_lut(uint32_t stick) {
    size_t index;

    if (stick >= APEX_ALC_MAX_SPEED_STICK) {
        return APEX_ALC_MAX_SPEED_MDEG_S;
    }
    for (index = 1U;
         index < sizeof(APEX_LINEAR_ALC_LUT) /
                     sizeof(APEX_LINEAR_ALC_LUT[0]);
         ++index) {
        const apex_look_lut_point_t upper = APEX_LINEAR_ALC_LUT[index];
        const apex_look_lut_point_t lower = APEX_LINEAR_ALC_LUT[index - 1U];
        if (stick <= upper.stick) {
            const uint32_t stick_span = upper.stick - lower.stick;
            const uint32_t speed_span =
                upper.speed_mdeg_s - lower.speed_mdeg_s;
            return lower.speed_mdeg_s + (uint32_t)(
                ((uint64_t)(stick - lower.stick) * speed_span +
                 stick_span / 2U) / stick_span);
        }
    }
    return APEX_ALC_MAX_SPEED_MDEG_S;
}

void apex_look_translator_init(apex_look_translator_t *translator) {
    if (translator != NULL) memset(translator, 0, sizeof(*translator));
}

void apex_look_translator_add(apex_look_translator_t *translator,
                              int32_t mouse_x, int32_t mouse_y) {
    if (translator == NULL) return;
    translator->pending_x = saturating_add_i32(
        translator->pending_x, mouse_x);
    translator->pending_y = saturating_add_i32(
        translator->pending_y, mouse_y);
}

bool apex_look_delta_to_stick(int32_t mouse_x, int32_t mouse_y,
                              uint32_t hold_us,
                              uint16_t native_sensitivity_q8_8,
                              int16_t *stick_x, int16_t *stick_y) {
    int64_t motion_x;
    int64_t motion_y;
    uint64_t motion_magnitude;
    uint64_t duration_q8_us;
    uint64_t saturation_motion;
    uint32_t speed_magnitude;
    uint32_t stick_magnitude;

    if (stick_x == NULL || stick_y == NULL || hold_us == 0U ||
        mouse_x < -APEX_GENERATED_MOUSE_DELTA_MAX ||
        mouse_x > APEX_GENERATED_MOUSE_DELTA_MAX ||
        mouse_y < -APEX_GENERATED_MOUSE_DELTA_MAX ||
        mouse_y > APEX_GENERATED_MOUSE_DELTA_MAX ||
        native_sensitivity_q8_8 == 0U) {
        return false;
    }
    motion_x = (int64_t)mouse_x * native_sensitivity_q8_8 *
               APEX_MOUSE_MDEG_PER_COUNT_AT_SENS_1;
    /* USB mouse Y is positive down; Xbox look Y is positive up. */
    motion_y = -(int64_t)mouse_y * native_sensitivity_q8_8 *
               APEX_MOUSE_MDEG_PER_COUNT_AT_SENS_1;
    if (motion_x == 0 && motion_y == 0) {
        *stick_x = 0;
        *stick_y = 0;
        return true;
    }
    motion_magnitude = integer_sqrt_u64(
        (uint64_t)(motion_x * motion_x) +
        (uint64_t)(motion_y * motion_y));
    duration_q8_us = (uint64_t)256U * hold_us;
    saturation_motion =
        ((uint64_t)APEX_ALC_MAX_SPEED_MDEG_S * duration_q8_us +
         UINT64_C(999999)) / UINT64_C(1000000);
    if (motion_magnitude >= saturation_motion) {
        stick_magnitude = INT16_MAX;
    } else {
        speed_magnitude = (uint32_t)(
            (motion_magnitude * UINT64_C(1000000) +
             duration_q8_us / 2U) / duration_q8_us);
        stick_magnitude = inverse_speed_lut(speed_magnitude);
    }
    *stick_x = (int16_t)((motion_x * stick_magnitude) /
                         (int64_t)motion_magnitude);
    *stick_y = (int16_t)((motion_y * stick_magnitude) /
                         (int64_t)motion_magnitude);
    return true;
}

bool apex_look_translator_service(apex_look_translator_t *translator,
                                  uint32_t now_ms,
                                  uint16_t native_sensitivity_q8_8,
                                  int16_t *stick_x, int16_t *stick_y) {
    int64_t motion_x;
    int64_t motion_y;
    uint64_t motion_magnitude;
    uint64_t speed_magnitude;
    uint32_t stick_magnitude;
    int64_t output_x;
    int64_t output_y;
    int64_t largest_axis;
    bool saturated_input = false;

    if (translator == NULL || stick_x == NULL || stick_y == NULL ||
        native_sensitivity_q8_8 == 0U) {
        return false;
    }
    if (!translator->clock_known) {
        translator->clock_known = true;
        translator->last_frame_ms = now_ms;
        return false;
    }
    if ((uint32_t)(now_ms - translator->last_frame_ms) <
        APEX_LOOK_FRAME_MS) {
        return false;
    }
    translator->last_frame_ms = now_ms;

    if (translator->pending_x == 0 && translator->pending_y == 0) {
        translator->residue_x_q8_mdeg = 0;
        translator->residue_y_q8_mdeg = 0;
        translator->output_x = 0;
        translator->output_y = 0;
        *stick_x = 0;
        *stick_y = 0;
        return true;
    }

    motion_x = (int64_t)translator->pending_x *
                   native_sensitivity_q8_8 *
                   APEX_MOUSE_MDEG_PER_COUNT_AT_SENS_1 +
               translator->residue_x_q8_mdeg;
    /* USB mouse Y is positive down; Xbox look Y is positive up. */
    motion_y = -(int64_t)translator->pending_y *
                   native_sensitivity_q8_8 *
                   APEX_MOUSE_MDEG_PER_COUNT_AT_SENS_1 +
               translator->residue_y_q8_mdeg;
    translator->pending_x = 0;
    translator->pending_y = 0;

    largest_axis = motion_x < 0 ? -motion_x : motion_x;
    if ((motion_y < 0 ? -motion_y : motion_y) > largest_axis) {
        largest_axis = motion_y < 0 ? -motion_y : motion_y;
    }
    if (largest_axis > APEX_MAX_FRAME_MOTION_Q8_MDEG) {
        motion_x = (motion_x * APEX_MAX_FRAME_MOTION_Q8_MDEG) /
                   largest_axis;
        motion_y = (motion_y * APEX_MAX_FRAME_MOTION_Q8_MDEG) /
                   largest_axis;
        saturated_input = true;
    }

    motion_magnitude = integer_sqrt_u64(
        (uint64_t)(motion_x * motion_x) +
        (uint64_t)(motion_y * motion_y));
    speed_magnitude =
        (motion_magnitude * UINT64_C(1000000) +
         (uint64_t)(256U * APEX_LOOK_FRAME_US) / 2U) /
        (uint64_t)(256U * APEX_LOOK_FRAME_US);
    if (saturated_input ||
        speed_magnitude >= APEX_ALC_MAX_SPEED_MDEG_S) {
        stick_magnitude = INT16_MAX;
    } else {
        stick_magnitude = inverse_speed_lut((uint32_t)speed_magnitude);
    }

    output_x = (motion_x * (int64_t)stick_magnitude) /
               (int64_t)motion_magnitude;
    output_y = (motion_y * (int64_t)stick_magnitude) /
               (int64_t)motion_magnitude;
    translator->output_x = (int16_t)output_x;
    translator->output_y = (int16_t)output_y;

    if (saturated_input ||
        speed_magnitude >= APEX_ALC_MAX_SPEED_MDEG_S) {
        /* A controller cannot represent motion beyond the game's turn cap.
         * Carrying that overflow would make the camera continue after the
         * user stopped, so saturation deliberately has no residue. */
        translator->residue_x_q8_mdeg = 0;
        translator->residue_y_q8_mdeg = 0;
    } else {
        const uint32_t actual_stick = (uint32_t)integer_sqrt_u64(
            (uint64_t)(output_x * output_x) +
            (uint64_t)(output_y * output_y));
        const uint32_t actual_speed = forward_speed_lut(actual_stick);
        const int64_t achieved_motion =
            ((int64_t)actual_speed * APEX_LOOK_FRAME_US * 256) /
            1000000;
        const int64_t achieved_x =
            actual_stick == 0U ? 0 :
            (achieved_motion * output_x) / actual_stick;
        const int64_t achieved_y =
            actual_stick == 0U ? 0 :
            (achieved_motion * output_y) / actual_stick;
        translator->residue_x_q8_mdeg = clamp_i64(
            motion_x - achieved_x,
            -APEX_RESIDUE_LIMIT_Q8_MDEG,
            APEX_RESIDUE_LIMIT_Q8_MDEG);
        translator->residue_y_q8_mdeg = clamp_i64(
            motion_y - achieved_y,
            -APEX_RESIDUE_LIMIT_Q8_MDEG,
            APEX_RESIDUE_LIMIT_Q8_MDEG);
    }

    *stick_x = translator->output_x;
    *stick_y = translator->output_y;
    return true;
}
