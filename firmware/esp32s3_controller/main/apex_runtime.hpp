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

void apex_runtime_reset();
bool apex_runtime_apply_parameter(uint16_t field_id, const char *value);
void apex_runtime_on_mouse_report(uint8_t buttons, int32_t dx, int32_t dy, int8_t wheel);
void apex_runtime_on_keyboard_binding(uint16_t bind_id, bool pressed);
void apex_runtime_tick();
bool apex_runtime_take_mouse_delta(int16_t *x, int16_t *y);
bool apex_runtime_take_keyboard_report(uint8_t report[8]);
bool apex_runtime_take_runtime_change(ApexRuntimeSnapshot *snapshot);
