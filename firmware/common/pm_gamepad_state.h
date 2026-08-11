#ifndef PM_GAMEPAD_STATE_H
#define PM_GAMEPAD_STATE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t buttons1;
    uint8_t buttons2;
    uint8_t left_trigger;
    uint8_t right_trigger;
    int16_t left_x;
    int16_t left_y;
    int16_t right_x;
    int16_t right_y;
} pm_gamepad_state_t;

#if defined(_MSC_VER)
#pragma pack(push, 1)
typedef struct {
    uint8_t report_id;
    uint8_t report_size;
    uint8_t buttons1;
    uint8_t buttons2;
    uint8_t left_trigger;
    uint8_t right_trigger;
    int16_t left_x;
    int16_t left_y;
    int16_t right_x;
    int16_t right_y;
    uint8_t reserved[6];
} pm_xinput_report_t;
#pragma pack(pop)
#else
typedef struct __attribute__((packed)) {
    uint8_t report_id;
    uint8_t report_size;
    uint8_t buttons1;
    uint8_t buttons2;
    uint8_t left_trigger;
    uint8_t right_trigger;
    int16_t left_x;
    int16_t left_y;
    int16_t right_x;
    int16_t right_y;
    uint8_t reserved[6];
} pm_xinput_report_t;
#endif

enum {
    PM_GAMEPAD_B1_DPAD_UP = 0x01,
    PM_GAMEPAD_B1_DPAD_DOWN = 0x02,
    PM_GAMEPAD_B1_DPAD_LEFT = 0x04,
    PM_GAMEPAD_B1_DPAD_RIGHT = 0x08,
    PM_GAMEPAD_B1_START = 0x10,
    PM_GAMEPAD_B1_BACK = 0x20,
    PM_GAMEPAD_B1_LEFT_STICK = 0x40,
    PM_GAMEPAD_B1_RIGHT_STICK = 0x80,
};

enum {
    PM_GAMEPAD_B2_LEFT_BUMPER = 0x01,
    PM_GAMEPAD_B2_RIGHT_BUMPER = 0x02,
    PM_GAMEPAD_B2_GUIDE = 0x04,
    PM_GAMEPAD_B2_A = 0x10,
    PM_GAMEPAD_B2_B = 0x20,
    PM_GAMEPAD_B2_X = 0x40,
    PM_GAMEPAD_B2_Y = 0x80,
};

#ifdef __cplusplus
extern "C" {
#endif

bool pm_gamepad_is_neutral(const pm_gamepad_state_t *state);
void pm_gamepad_to_xinput(const pm_gamepad_state_t *state,
                          pm_xinput_report_t *report);
int16_t pm_gamepad_saturating_add_i16(int16_t left, int16_t right);
uint8_t pm_gamepad_saturating_add_u8(uint8_t left, uint8_t right);
void pm_gamepad_radial_compose(int16_t physical_x,
                               int16_t physical_y,
                               int16_t overlay_x,
                               int16_t overlay_y,
                               uint16_t radial_max,
                               int16_t *out_x,
                               int16_t *out_y);

#ifdef __cplusplus
}
#endif

#endif
