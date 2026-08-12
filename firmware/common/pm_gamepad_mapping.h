#ifndef PM_GAMEPAD_MAPPING_H
#define PM_GAMEPAD_MAPPING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pm_gamepad_state.h"

enum {
    PM_GAMEPAD_MAPPING_VERSION = 2,
    PM_GAMEPAD_MAPPING_LEGACY_VERSION = 1,
    PM_GAMEPAD_MAPPING_MAX_ENTRIES = 64,
    PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE = 216,
    PM_GAMEPAD_PHYSICAL_KEY_SLOTS = 6,
    PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS = 8,
};

enum {
    PM_GAMEPAD_TARGET_A = 1,
    PM_GAMEPAD_TARGET_B,
    PM_GAMEPAD_TARGET_X,
    PM_GAMEPAD_TARGET_Y,
    PM_GAMEPAD_TARGET_LB,
    PM_GAMEPAD_TARGET_RB,
    PM_GAMEPAD_TARGET_LT,
    PM_GAMEPAD_TARGET_RT,
    PM_GAMEPAD_TARGET_BACK,
    PM_GAMEPAD_TARGET_START,
    PM_GAMEPAD_TARGET_GUIDE,
    PM_GAMEPAD_TARGET_DPAD_UP,
    PM_GAMEPAD_TARGET_DPAD_DOWN,
    PM_GAMEPAD_TARGET_DPAD_LEFT,
    PM_GAMEPAD_TARGET_DPAD_RIGHT,
    PM_GAMEPAD_TARGET_LS_CLICK,
    PM_GAMEPAD_TARGET_RS_CLICK,
    PM_GAMEPAD_TARGET_LS_UP,
    PM_GAMEPAD_TARGET_LS_DOWN,
    PM_GAMEPAD_TARGET_LS_LEFT,
    PM_GAMEPAD_TARGET_LS_RIGHT,
    PM_GAMEPAD_TARGET_RS_UP,
    PM_GAMEPAD_TARGET_RS_DOWN,
    PM_GAMEPAD_TARGET_RS_LEFT,
    PM_GAMEPAD_TARGET_RS_RIGHT,
    PM_GAMEPAD_TARGET_RS_VECTOR,
    PM_GAMEPAD_TARGET_COUNT = PM_GAMEPAD_TARGET_RS_VECTOR,
};

enum {
    PM_GAMEPAD_SOURCE_KEY_A = 0x0004,
    PM_GAMEPAD_SOURCE_KEY_D = 0x0007,
    PM_GAMEPAD_SOURCE_KEY_E = 0x0008,
    PM_GAMEPAD_SOURCE_KEY_M = 0x0010,
    PM_GAMEPAD_SOURCE_KEY_Q = 0x0014,
    PM_GAMEPAD_SOURCE_KEY_R = 0x0015,
    PM_GAMEPAD_SOURCE_KEY_S = 0x0016,
    PM_GAMEPAD_SOURCE_KEY_W = 0x001A,
    PM_GAMEPAD_SOURCE_KEY_ENTER = 0x0028,
    PM_GAMEPAD_SOURCE_KEY_ESCAPE = 0x0029,
    PM_GAMEPAD_SOURCE_KEY_TAB = 0x002B,
    PM_GAMEPAD_SOURCE_KEY_SPACE = 0x002C,
    PM_GAMEPAD_SOURCE_KEY_ARROW_RIGHT = 0x004F,
    PM_GAMEPAD_SOURCE_KEY_ARROW_LEFT = 0x0050,
    PM_GAMEPAD_SOURCE_KEY_ARROW_DOWN = 0x0051,
    PM_GAMEPAD_SOURCE_KEY_ARROW_UP = 0x0052,
    PM_GAMEPAD_SOURCE_KEY_LEFT_CTRL = 0x00E0,
    PM_GAMEPAD_SOURCE_KEY_LEFT_SHIFT = 0x00E1,
    PM_GAMEPAD_SOURCE_MOUSE_BUTTON_1 = 0x0101,
    PM_GAMEPAD_SOURCE_MOUSE_BUTTON_2 = 0x0102,
    PM_GAMEPAD_SOURCE_MOUSE_BUTTON_3 = 0x0103,
    PM_GAMEPAD_SOURCE_MOUSE_BUTTON_4 = 0x0104,
    PM_GAMEPAD_SOURCE_WHEEL_UP = 0x0201,
    PM_GAMEPAD_SOURCE_WHEEL_DOWN = 0x0202,
    PM_GAMEPAD_SOURCE_WHEEL_LEFT = 0x0203,
    PM_GAMEPAD_SOURCE_WHEEL_RIGHT = 0x0204,
    PM_GAMEPAD_SOURCE_MOUSE_XY = 0x0301,
};

enum {
    PM_GAMEPAD_MAPPING_ADD = 0,
    PM_GAMEPAD_MAPPING_REMOVE = 1,
    PM_GAMEPAD_MAPPING_CLEAR_TARGET = 2,
    PM_GAMEPAD_MAPPING_RESET_DEFAULTS = 3,
    PM_GAMEPAD_MAPPING_SET_SENSITIVITY = 4,
    PM_GAMEPAD_MAPPING_SET_DEADZONE = 5,
    PM_GAMEPAD_MAPPING_REPLACE_TARGET = 6,
    PM_GAMEPAD_MAPPING_SET_INVENTORY_MOUSE = 7,
    PM_GAMEPAD_MAPPING_RESET_INVENTORY_MOUSE = 8,
};

enum {
    PM_GAMEPAD_TUNING_INVERT_X = 0x01,
    PM_GAMEPAD_TUNING_INVERT_Y = 0x02,
    PM_GAMEPAD_TUNING_VALID_FLAGS = 0x03,
    PM_GAMEPAD_SENSITIVITY_MIN = 16,
    PM_GAMEPAD_SENSITIVITY_MAX = 8192,
    PM_GAMEPAD_CURVE_MIN = 64,
    PM_GAMEPAD_CURVE_MAX = 512,
};

typedef enum {
    PM_GAMEPAD_VALIDATION_OK = 0,
    PM_GAMEPAD_VALIDATION_NULL,
    PM_GAMEPAD_VALIDATION_COUNT,
    PM_GAMEPAD_VALIDATION_TARGET,
    PM_GAMEPAD_VALIDATION_SOURCE,
    PM_GAMEPAD_VALIDATION_TUNING,
    PM_GAMEPAD_VALIDATION_FLAGS,
    PM_GAMEPAD_VALIDATION_STALE_REVISION,
    PM_GAMEPAD_VALIDATION_OPERATION,
    PM_GAMEPAD_VALIDATION_NOT_FOUND,
    PM_GAMEPAD_VALIDATION_REVISION_OVERFLOW,
} pm_gamepad_validation_error_t;

typedef struct {
    uint8_t target;
    uint16_t source;
} pm_gamepad_mapping_entry_t;

typedef struct {
    uint32_t revision;
    uint8_t count;
    pm_gamepad_mapping_entry_t entries[PM_GAMEPAD_MAPPING_MAX_ENTRIES];
    uint16_t sensitivity_q8_8;
    uint16_t deadzone;
    uint16_t curve_q8_8;
    uint16_t radial_max;
    uint8_t flags;
    uint8_t reserved;
    /* Indexed by physical mouse button 1..8. Zero leaves that button
     * unassigned while the Apex inventory (Tab) layer is active. */
    uint8_t inventory_mouse_targets[PM_GAMEPAD_INVENTORY_MOUSE_BUTTONS];
} pm_gamepad_mapping_t;

typedef struct {
    pm_gamepad_validation_error_t error;
    uint16_t duplicate_count;
} pm_gamepad_validation_t;

typedef struct {
    uint8_t modifiers;
    uint8_t keys[PM_GAMEPAD_PHYSICAL_KEY_SLOTS];
    uint8_t mouse_buttons;
    /* Signed USB HID mouse counts (positive right/down). The ESP runtime
     * normally consumes these through apex_look_translator; this field stays
     * available for deterministic mapping tests and non-Apex callers. */
    int16_t mouse_x;
    int16_t mouse_y;
    int8_t wheel_vertical;
    int8_t wheel_horizontal;
} pm_gamepad_physical_t;

#ifdef __cplusplus
extern "C" {
#endif

void pm_gamepad_mapping_defaults(pm_gamepad_mapping_t *out);
bool pm_gamepad_mapping_upgrade_legacy_defaults(pm_gamepad_mapping_t *mapping);
bool pm_gamepad_mapping_validate(const pm_gamepad_mapping_t *mapping,
                                 pm_gamepad_validation_t *result);
bool pm_gamepad_mapping_mutate(const pm_gamepad_mapping_t *current,
                               uint32_t expected_revision,
                               uint8_t operation, uint8_t target,
                               uint16_t source,
                               pm_gamepad_mapping_t *next,
                               pm_gamepad_validation_t *result);
size_t pm_gamepad_mapping_encode(const pm_gamepad_mapping_t *mapping,
                                 uint8_t *bytes, size_t capacity);
bool pm_gamepad_mapping_decode(const uint8_t *bytes, size_t length,
                               pm_gamepad_mapping_t *out);
void pm_gamepad_mapping_apply(const pm_gamepad_mapping_t *mapping,
                              const pm_gamepad_physical_t *physical,
                              pm_gamepad_state_t *state);
void pm_gamepad_mapping_apply_inventory_mouse(
    const pm_gamepad_mapping_t *mapping, uint8_t mouse_buttons,
    pm_gamepad_state_t *state);

#ifdef __cplusplus
}
#endif

#endif
