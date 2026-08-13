#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct ApexRuntimeSnapshot {
    uint8_t phase;
    bool jitter_active;
    bool armor_armed;
    bool lmb;
    bool rmb;
    bool shift;
    bool e;
    bool space;
    bool w;
    bool keys_released;
};

struct ApexMouseOutput {
    int16_t x;
    int16_t y;
    uint8_t generated_buttons;
};

enum ApexGamepadTargetBits : uint32_t {
    APEX_GAMEPAD_TARGET_E = 1u << 0,
    APEX_GAMEPAD_TARGET_W = 1u << 1,
    APEX_GAMEPAD_TARGET_CROUCH = 1u << 2,
    APEX_GAMEPAD_TARGET_TAB = 1u << 3,
    APEX_GAMEPAD_TARGET_SPACE = 1u << 4,
    APEX_GAMEPAD_TARGET_SHIFT = 1u << 5,
    APEX_GAMEPAD_TARGET_VALID_MASK =
        APEX_GAMEPAD_TARGET_E | APEX_GAMEPAD_TARGET_W |
        APEX_GAMEPAD_TARGET_CROUCH | APEX_GAMEPAD_TARGET_TAB |
        APEX_GAMEPAD_TARGET_SPACE | APEX_GAMEPAD_TARGET_SHIFT,
};

struct ApexGamepadOutput {
    // Optional legacy radial right-stick layer.
    int16_t right_x;
    int16_t right_y;
    // Mouse-mode jitter delta and the time until its next delta. In Joystick
    // mode gamepad_runtime converts this relative motion into an equivalent
    // temporary right-stick velocity; it is never emitted as HID mouse input.
    int16_t mouse_jitter_x;
    int16_t mouse_jitter_y;
    uint32_t mouse_jitter_hold_us;
    uint32_t target_bits;
    bool pending;
};

void apex_runtime_reset();
bool apex_runtime_apply_parameter(uint16_t field_id, const char *value);
void apex_runtime_set_joystick_output(bool enabled, int64_t now_us);
void apex_runtime_on_mouse_report(uint8_t buttons, int32_t dx, int32_t dy,
                                  int8_t wheel, int64_t now_us,
                                  int16_t *overlay_x, int16_t *overlay_y,
                                  bool joystick_output = false);
void apex_runtime_on_keyboard_binding(uint16_t bind_id, bool pressed, int64_t now_us);
// Physical USB keyboard labels are matched against the controller-owned Apex
// bind fields. No desktop-side key-to-action table participates.
void apex_runtime_on_physical_keyboard_binding(const char *label, bool pressed,
                                               int64_t now_us);
// Advances generated keyboard phases by wall-clock deadlines.  Passing the
// scheduler time instead of advancing once per task iteration guarantees that
// every HID edge remains visible for at least one USB polling interval.
void apex_runtime_tick(int64_t now_us);
bool apex_runtime_take_scheduled_mouse_output(int64_t now_us,
                                              ApexMouseOutput *output);
bool apex_runtime_take_gamepad_output(int64_t now_us,
                                      ApexGamepadOutput *output);
uint8_t apex_runtime_generated_mouse_buttons();
void apex_runtime_cancel_generated_output(int64_t now_us);
bool apex_runtime_take_keyboard_report(uint8_t report[8]);
// True only while a controller-visible Apex state edge is waiting to be
// published. Mouse coordinates and stationary polling never set this flag.
bool apex_runtime_has_runtime_change();
bool apex_runtime_take_runtime_change(ApexRuntimeSnapshot *snapshot);
