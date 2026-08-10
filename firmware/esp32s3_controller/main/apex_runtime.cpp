#include "apex_runtime.hpp"
#include "apex_parameters.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

namespace {

enum ApexPhase : uint8_t {
    PHASE_IDLE = 0,
    PHASE_E = 1,
    PHASE_SEQUENCE = 2,
    PHASE_SUPERGLIDE = 3,
    PHASE_ROPE = 4,
    PHASE_ARMOR = 5,
};

constexpr size_t MAX_BIND_BYTES = 48;
constexpr size_t BINDING_COUNT = 9;
constexpr uint8_t KEY_E = 0x08;
constexpr uint8_t KEY_W = 0x1A;
constexpr uint8_t KEY_C = 0x06;
constexpr uint8_t KEY_SPACE = 0x2C;
constexpr uint8_t MOD_LSHIFT = 0x02;
// 1 kHz keyboards poll every millisecond, but the ESP->RP link and the host IN
// poll are not phase locked.  Six milliseconds gives every generated state a
// safe observation window without making Apex actions feel sluggish.
constexpr int64_t GENERATED_KEY_DWELL_US = 6000;

struct ApexState {
    uint8_t previous_buttons = 0;
    uint8_t phase = PHASE_IDLE;
    uint8_t phase_step = 0;
    // The persisted field (master) controls whether jitter is allowed at all.
    // The runtime flag is toggled by the configured CapsLock edge.  Keeping
    // these separate prevents a disabled feature from being re-enabled by a
    // stale key event and lets the controller report the actual live state.
    bool jitter_enabled = false;
    bool jitter_active = false;
    bool e_action_enabled = true;
    bool armor_enabled = true;
    bool sequence_enabled = true;
    bool superglide_enabled = true;
    bool quick_rope_enabled = true;
    bool armor_armed = false;
    bool lmb = false;
    bool rmb = false;
    bool shift = false;
    bool e = false;
    bool space = false;
    bool w = false;
    uint16_t stationary_reports = 0;
    uint16_t armor_idle_reports = 20;
    uint8_t resolution = 0;
    int16_t pending_x = 0;
    int16_t pending_y = 0;
    bool mouse_pending = false;
    uint8_t keyboard_report[8] = {};
    bool keyboard_pending = false;
    int64_t next_phase_step_us = 0;
    bool changed = true;
    bool keys_released = true;
    // Fields 12..20 map to neutral runtime bind IDs 1..9.
    char bindings[BINDING_COUNT][MAX_BIND_BYTES + 1] = {};
};

ApexState state;

bool parse_bool_value(const char *value, bool fallback)
{
    if (value == nullptr) return fallback;
    if (strcmp(value, "1") == 0 || strcmp(value, "true") == 0 || strcmp(value, "on") == 0) return true;
    if (strcmp(value, "0") == 0 || strcmp(value, "false") == 0 || strcmp(value, "off") == 0) return false;
    return fallback;
}

void copy_binding(size_t index, const char *value)
{
    if (index >= BINDING_COUNT || value == nullptr) return;
    strncpy(state.bindings[index], value, MAX_BIND_BYTES);
    state.bindings[index][MAX_BIND_BYTES] = '\0';
}

bool bind_matches(const char *received, const char *configured)
{
    const auto equals_ignore_case = [](const char *left, const char *right) {
        if (left == nullptr || right == nullptr) return false;
        while (*left != '\0' && *right != '\0') {
            char l = *left++;
            char r = *right++;
            if (l >= 'A' && l <= 'Z') l = static_cast<char>(l - 'A' + 'a');
            if (r >= 'A' && r <= 'Z') r = static_cast<char>(r - 'A' + 'a');
            if (l != r) return false;
        }
        return *left == '\0' && *right == '\0';
    };
    if (received == nullptr || configured == nullptr || *configured == '\0' ||
        equals_ignore_case(configured, "Unbound")) {
        return false;
    }
    if (equals_ignore_case(received, configured)) return true;
    if ((equals_ignore_case(received, "Left Ctrl") &&
         (equals_ignore_case(configured, "Left Control") || equals_ignore_case(configured, "LCtrl"))) ||
        (equals_ignore_case(received, "Right Ctrl") &&
         (equals_ignore_case(configured, "Right Control") || equals_ignore_case(configured, "RCtrl")))) {
        return true;
    }
    return false;
}

const char *mouse_button_label(uint8_t button)
{
    static const char *const labels[] = {
        "Mouse Left", "Mouse Right", "Mouse Middle", "Mouse 4",
        "Mouse 5", "Mouse 6", "Mouse 7", "Mouse 8",
    };
    return button < sizeof(labels) / sizeof(labels[0]) ? labels[button] : nullptr;
}

void mark_changed() { state.changed = true; }

void clear_keyboard_report()
{
    memset(state.keyboard_report, 0, sizeof(state.keyboard_report));
    state.keyboard_pending = true;
    state.lmb = false;
    state.rmb = false;
    state.shift = false;
    state.e = false;
    state.space = false;
    state.w = false;
    state.keys_released = true;
}

void set_keyboard_report(uint8_t modifiers, uint8_t first, uint8_t second = 0)
{
    memset(state.keyboard_report, 0, sizeof(state.keyboard_report));
    state.keyboard_report[0] = modifiers;
    state.keyboard_report[2] = first;
    state.keyboard_report[3] = second;
    state.keyboard_pending = true;
    state.keys_released = false;
    state.shift = (modifiers & MOD_LSHIFT) != 0;
    state.e = first == KEY_E || second == KEY_E;
    state.space = first == KEY_SPACE || second == KEY_SPACE;
    state.w = first == KEY_W || second == KEY_W;
}

void begin_phase(ApexPhase phase)
{
    state.phase = phase;
    state.phase_step = 0;
    state.next_phase_step_us = 0;
    mark_changed();
}

void advance_phase()
{
    switch (state.phase) {
        case PHASE_E:
            if (state.phase_step++ & 1u) clear_keyboard_report();
            else set_keyboard_report(0, KEY_E);
            break;
        case PHASE_SEQUENCE:
            if (state.phase_step == 0) set_keyboard_report(0, KEY_SPACE);
            else if (state.phase_step == 1) set_keyboard_report(MOD_LSHIFT, KEY_SPACE);
            else if (state.phase_step == 2) set_keyboard_report(MOD_LSHIFT, KEY_W);
            else { clear_keyboard_report(); begin_phase(PHASE_IDLE); }
            ++state.phase_step;
            break;
        case PHASE_SUPERGLIDE:
            if (state.phase_step == 0) set_keyboard_report(0, KEY_SPACE);
            else if (state.phase_step == 1) set_keyboard_report(0, KEY_C);
            else { clear_keyboard_report(); begin_phase(PHASE_IDLE); }
            ++state.phase_step;
            break;
        case PHASE_ROPE:
            if (state.phase_step == 0) set_keyboard_report(MOD_LSHIFT, KEY_E);
            else { clear_keyboard_report(); begin_phase(PHASE_IDLE); }
            ++state.phase_step;
            break;
        case PHASE_ARMOR:
            if (state.phase_step++ == 0) {
                set_keyboard_report(0, KEY_E);
            } else {
                clear_keyboard_report();
                state.armor_armed = false;
                begin_phase(PHASE_IDLE);
            }
            break;
        default:
            break;
    }
}

} // namespace

void apex_runtime_reset()
{
    state = ApexState{};
    for (size_t index = 0; index < apex_parameter_count(); ++index) {
        const apex_parameter_definition_t *definition = apex_parameter_at(index);
        if (definition != nullptr) {
            (void)apex_runtime_apply_parameter(definition->field_id,
                                               definition->default_value);
        }
    }
    mark_changed();
}

bool apex_runtime_apply_parameter(uint16_t field_id, const char *value)
{
    if (value == nullptr) return false;
    switch (field_id) {
        case 6: state.e_action_enabled = parse_bool_value(value, state.e_action_enabled); break;
        case 7:
            state.jitter_enabled = parse_bool_value(value, state.jitter_enabled);
            state.jitter_active = state.jitter_enabled;
            break;
        case 8: state.armor_enabled = parse_bool_value(value, state.armor_enabled); break;
        case 9: state.sequence_enabled = parse_bool_value(value, state.sequence_enabled); break;
        case 10: state.superglide_enabled = parse_bool_value(value, state.superglide_enabled); break;
        case 11: state.quick_rope_enabled = parse_bool_value(value, state.quick_rope_enabled); break;
        case 21: {
            char *end = nullptr;
            const long idle = strtol(value, &end, 10);
            if (end == value || *end != '\0' || idle < 1 || idle > 1000) return false;
            state.armor_idle_reports = static_cast<uint16_t>(idle);
            break;
        }
        case 22:
            if (strcmp(value, "1920x1080") == 0) state.resolution = 0;
            else if (strcmp(value, "2560x1440") == 0) state.resolution = 1;
            else return false;
            break;
        case 12: case 13: case 14: case 15: case 16:
        case 17: case 18: case 19: case 20:
            copy_binding(static_cast<size_t>(field_id - 12), value);
            break;
        default:
            return false;
    }
    mark_changed();
    return true;
}

void apex_runtime_on_mouse_report(uint8_t buttons, int32_t dx, int32_t dy, int8_t wheel)
{
    const bool previous_lmb = state.lmb;
    const bool previous_rmb = state.rmb;
    const uint8_t pressed = buttons & static_cast<uint8_t>(~state.previous_buttons);
    const uint8_t released = state.previous_buttons & static_cast<uint8_t>(~buttons);
    state.lmb = (buttons & 1u) != 0;
    state.rmb = (buttons & 2u) != 0;
    if (dx == 0 && dy == 0) {
        if (state.stationary_reports < UINT16_MAX) ++state.stationary_reports;
    } else {
        state.stationary_reports = 0;
    }
    if (state.jitter_enabled && state.jitter_active && state.lmb && state.rmb) {
        const int16_t overlay = (state.stationary_reports & 1u) == 0 ? 1 : -1;
        state.pending_x = static_cast<int16_t>(state.pending_x + overlay);
        state.pending_y = static_cast<int16_t>(state.pending_y - overlay);
        state.mouse_pending = true;
    }
    for (uint8_t button = 0; button < 8; ++button) {
        const uint8_t mask = static_cast<uint8_t>(1u << button);
        const char *label = mouse_button_label(button);
        if (label == nullptr) continue;
        for (uint16_t bind_id = 1; bind_id <= 2; ++bind_id) {
            if (!bind_matches(label, state.bindings[bind_id - 1])) continue;
            if ((pressed & mask) != 0) apex_runtime_on_keyboard_binding(bind_id, true);
            if ((released & mask) != 0) apex_runtime_on_keyboard_binding(bind_id, false);
        }
    }
    if (wheel > 0 && bind_matches("Wheel Up", state.bindings[8])) {
        apex_runtime_on_keyboard_binding(9, true);
        apex_runtime_on_keyboard_binding(9, false);
    }
    if (state.armor_enabled && state.armor_armed && (released & (1u << 5)) != 0 &&
        state.stationary_reports >= state.armor_idle_reports) begin_phase(PHASE_ARMOR);
    state.previous_buttons = buttons;
    // Coordinates and stationary-report accounting belong to the 1000 Hz HID
    // fast path, not to controller state telemetry. Publishing them as a
    // runtime change can overrun the reliable PM1 event window before the PC
    // has time to ACK it. Only button state that is actually present in the
    // public runtime snapshot is an event-worthy transition here.
    if (state.lmb != previous_lmb || state.rmb != previous_rmb) {
        mark_changed();
    }
}

void apex_runtime_on_keyboard_binding(uint16_t bind_id, bool pressed)
{
    switch (bind_id) {
        case 1: if (pressed && state.e_action_enabled) begin_phase(PHASE_E); break;
        case 2: if (pressed && state.sequence_enabled) begin_phase(PHASE_SEQUENCE); break;
        case 3:
            // CapsLock is a runtime toggle, never a second master enable.
            // Press edges only; key-up must not toggle or clear mouse state.
            if (pressed && state.jitter_enabled) {
                state.jitter_active = !state.jitter_active;
                mark_changed();
            }
            break;
        case 4: if (pressed && state.armor_enabled) { state.armor_armed = true; mark_changed(); } break;
        case 5: state.shift = pressed; break;
        case 6:
            state.e = pressed;
            if (!pressed && state.armor_enabled && state.armor_armed &&
                state.stationary_reports >= state.armor_idle_reports) {
                begin_phase(PHASE_ARMOR);
            } else if (!pressed && state.quick_rope_enabled && state.shift) {
                begin_phase(PHASE_ROPE);
            }
            break;
        case 7: state.space = pressed; break;
        case 8: state.w = pressed; break;
        case 9: if (pressed && state.superglide_enabled) begin_phase(PHASE_SUPERGLIDE); break;
        default: break;
    }
    if (!pressed && (bind_id == 1 || bind_id == 2)) {
        clear_keyboard_report();
        begin_phase(PHASE_IDLE);
    }
    mark_changed();
}

void apex_runtime_on_physical_keyboard_binding(const char *label, bool pressed)
{
    if (label == nullptr || *label == '\0') return;
    for (uint16_t bind_id = 1; bind_id <= BINDING_COUNT; ++bind_id) {
        if (bind_matches(label, state.bindings[bind_id - 1])) {
            apex_runtime_on_keyboard_binding(bind_id, pressed);
        }
    }
}

void apex_runtime_tick(int64_t now_us)
{
    if (state.phase == PHASE_IDLE || now_us < 0) return;
    if (state.next_phase_step_us != 0 && now_us < state.next_phase_step_us) return;
    advance_phase();
    state.next_phase_step_us = now_us + GENERATED_KEY_DWELL_US;
}

bool apex_runtime_take_mouse_delta(int16_t *x, int16_t *y)
{
    if (x == nullptr || y == nullptr || !state.mouse_pending) return false;
    *x = state.pending_x;
    *y = state.pending_y;
    state.pending_x = 0;
    state.pending_y = 0;
    state.mouse_pending = false;
    return true;
}

bool apex_runtime_take_keyboard_report(uint8_t report[8])
{
    if (report == nullptr || !state.keyboard_pending) return false;
    memcpy(report, state.keyboard_report, 8);
    state.keyboard_pending = false;
    return true;
}

bool apex_runtime_has_runtime_change()
{
    return state.changed;
}

bool apex_runtime_take_runtime_change(ApexRuntimeSnapshot *snapshot)
{
    if (snapshot == nullptr || !state.changed) return false;
    snapshot->phase = state.phase;
    snapshot->jitter_active = state.jitter_enabled && state.jitter_active;
    snapshot->armor_armed = state.armor_armed;
    snapshot->lmb = state.lmb;
    snapshot->rmb = state.rmb;
    snapshot->shift = state.shift;
    snapshot->e = state.e;
    snapshot->space = state.space;
    snapshot->w = state.w;
    snapshot->keys_released = state.keys_released;
    state.changed = false;
    return true;
}
