#include "apex_runtime.hpp"
#include "apex_parameters.h"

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

enum KeyboardAction : uint8_t {
    ACTION_NONE = 0,
    ACTION_E_REPEAT,
    ACTION_MOVEMENT,
    ACTION_SUPERGLIDE,
    ACTION_ROPE,
    ACTION_ARMOR_E,
};

constexpr size_t MAX_BIND_BYTES = 48;
constexpr size_t BINDING_COUNT = 9;
constexpr uint8_t KEY_E = 0x08;
constexpr uint8_t KEY_W = 0x1A;
constexpr uint8_t KEY_C = 0x06;
constexpr uint8_t KEY_SPACE = 0x2C;
constexpr uint8_t MOD_LSHIFT = 0x02;
constexpr int64_t GENERATED_KEY_DWELL_US = 4000;
constexpr int64_t E_REPEAT_GAP_US = 5000;

struct ApexState {
    uint8_t previous_buttons = 0;
    uint8_t phase = PHASE_IDLE;
    bool jitter_enabled = false;
    bool jitter_active = false;
    bool e_action_enabled = false;
    bool armor_enabled = false;
    bool sequence_enabled = false;
    bool superglide_enabled = false;
    bool quick_rope_enabled = false;
    bool armor_armed = false;
    bool lmb = false;
    bool rmb = false;
    bool shift = false;
    bool e = false;
    bool space = false;
    bool w = false;
    bool e_action_held = false;
    bool movement_held = false;
    uint16_t stationary_reports = 0;
    uint16_t armor_idle_reports = 20;
    uint8_t resolution = 0;
    int16_t pending_x = 0;
    int16_t pending_y = 0;
    bool mouse_pending = false;
    uint8_t keyboard_report[8] = {};
    bool keyboard_pending = false;
    bool keys_released = true;
    KeyboardAction keyboard_action = ACTION_NONE;
    KeyboardAction pending_one_shot = ACTION_NONE;
    uint8_t keyboard_step = 0;
    uint8_t movement_taps_remaining = 0;
    uint8_t rope_taps_remaining = 0;
    uint8_t cadence_index = 0;
    int64_t next_keyboard_us = 0;
    int64_t last_now_us = 0;
    bool changed = true;
    char bindings[BINDING_COUNT][MAX_BIND_BYTES + 1] = {};
};

ApexState state;
bool runtime_initialized = false;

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

uint8_t phase_for_action(KeyboardAction action)
{
    switch (action) {
        case ACTION_E_REPEAT: return PHASE_E;
        case ACTION_MOVEMENT: return PHASE_SEQUENCE;
        case ACTION_SUPERGLIDE: return PHASE_SUPERGLIDE;
        case ACTION_ROPE: return PHASE_ROPE;
        case ACTION_ARMOR_E: return PHASE_ARMOR;
        default: return PHASE_IDLE;
    }
}

uint8_t priority_for_action(KeyboardAction action)
{
    switch (action) {
        case ACTION_ARMOR_E: return 4;
        case ACTION_SUPERGLIDE:
        case ACTION_ROPE: return 3;
        case ACTION_MOVEMENT: return 2;
        case ACTION_E_REPEAT: return 1;
        default: return 0;
    }
}

bool report_is_neutral()
{
    for (size_t index = 0; index < sizeof(state.keyboard_report); ++index) {
        if (state.keyboard_report[index] != 0) return false;
    }
    return true;
}

void set_keyboard_report(uint8_t modifiers, uint8_t first, uint8_t second = 0)
{
    memset(state.keyboard_report, 0, sizeof(state.keyboard_report));
    state.keyboard_report[0] = modifiers;
    state.keyboard_report[2] = first;
    state.keyboard_report[3] = second;
    state.keyboard_pending = true;
    state.keys_released = modifiers == 0 && first == 0 && second == 0;
}

void clear_keyboard_report()
{
    set_keyboard_report(0, 0);
}

KeyboardAction held_background_action()
{
    if (state.movement_held && state.sequence_enabled) return ACTION_MOVEMENT;
    if (state.e_action_held && state.e_action_enabled) return ACTION_E_REPEAT;
    return ACTION_NONE;
}

void configure_action(KeyboardAction action, int64_t due_us)
{
    state.keyboard_action = action;
    state.phase = phase_for_action(action);
    state.keyboard_step = 0;
    state.next_keyboard_us = due_us;
    if (action == ACTION_MOVEMENT) state.movement_taps_remaining = 0;
    if (action == ACTION_ROPE) state.rope_taps_remaining = 3;
    mark_changed();
}

void finish_action(int64_t now_us)
{
    const KeyboardAction background = held_background_action();
    if (background == ACTION_NONE) {
        configure_action(ACTION_NONE, 0);
        return;
    }
    configure_action(background, now_us + GENERATED_KEY_DWELL_US);
}

void cancel_current_action(int64_t now_us, bool resume_background)
{
    if (!state.keys_released || !report_is_neutral()) clear_keyboard_report();
    const KeyboardAction background = resume_background ? held_background_action() : ACTION_NONE;
    configure_action(background,
                     background == ACTION_NONE ? 0 : now_us + GENERATED_KEY_DWELL_US);
}

void request_one_shot(KeyboardAction action, int64_t now_us)
{
    if (action == ACTION_NONE) return;
    if (state.keyboard_pending) {
        if (priority_for_action(action) > priority_for_action(state.pending_one_shot)) {
            state.pending_one_shot = action;
        }
        return;
    }
    if (priority_for_action(action) < priority_for_action(state.keyboard_action)) return;
    const bool needs_neutral = !state.keys_released || !report_is_neutral();
    if (needs_neutral) {
        clear_keyboard_report();
        configure_action(action, now_us + GENERATED_KEY_DWELL_US);
    } else {
        configure_action(action, now_us);
    }
}

void start_background_if_idle(int64_t now_us)
{
    if (state.keyboard_action != ACTION_NONE) return;
    const KeyboardAction background = held_background_action();
    if (background != ACTION_NONE) configure_action(background, now_us);
}

void advance_keyboard_action(int64_t now_us)
{
    switch (state.keyboard_action) {
        case ACTION_E_REPEAT:
            if (!state.e_action_held || !state.e_action_enabled) {
                cancel_current_action(now_us, true);
            } else if (state.keyboard_step == 0) {
                set_keyboard_report(0, KEY_E);
                state.keyboard_step = 1;
                state.next_keyboard_us = now_us + GENERATED_KEY_DWELL_US;
            } else {
                clear_keyboard_report();
                state.keyboard_step = 0;
                state.next_keyboard_us = now_us + E_REPEAT_GAP_US;
            }
            break;

        case ACTION_MOVEMENT:
            if (!state.movement_held || !state.sequence_enabled) {
                cancel_current_action(now_us, true);
                break;
            }
            switch (state.keyboard_step) {
                case 0:
                    set_keyboard_report(0, KEY_SPACE);
                    state.keyboard_step = 1;
                    break;
                case 1:
                    clear_keyboard_report();
                    state.keyboard_step = 2;
                    break;
                case 2:
                    set_keyboard_report(MOD_LSHIFT, 0);
                    state.movement_taps_remaining = static_cast<uint8_t>(3u + state.cadence_index % 5u);
                    ++state.cadence_index;
                    state.keyboard_step = 3;
                    break;
                case 3:
                    set_keyboard_report(MOD_LSHIFT, KEY_W);
                    state.keyboard_step = 4;
                    break;
                case 4:
                    set_keyboard_report(MOD_LSHIFT, 0);
                    if (state.movement_taps_remaining > 0) --state.movement_taps_remaining;
                    state.keyboard_step = state.movement_taps_remaining == 0 ? 5 : 3;
                    break;
                default:
                    clear_keyboard_report();
                    state.keyboard_step = 0;
                    break;
            }
            state.next_keyboard_us = now_us + GENERATED_KEY_DWELL_US;
            break;

        case ACTION_SUPERGLIDE:
            if (state.keyboard_step == 0) {
                set_keyboard_report(0, KEY_SPACE);
            } else if (state.keyboard_step == 1) {
                set_keyboard_report(0, KEY_SPACE, KEY_C);
            } else if (state.keyboard_step == 2) {
                set_keyboard_report(0, KEY_SPACE);
            } else {
                clear_keyboard_report();
                finish_action(now_us);
                break;
            }
            ++state.keyboard_step;
            state.next_keyboard_us = now_us + GENERATED_KEY_DWELL_US;
            break;

        case ACTION_ROPE:
            if (state.keyboard_step == 0) {
                set_keyboard_report(0, KEY_SPACE);
                state.keyboard_step = 1;
            } else {
                clear_keyboard_report();
                if (state.rope_taps_remaining > 0) --state.rope_taps_remaining;
                if (state.rope_taps_remaining == 0) {
                    finish_action(now_us);
                    break;
                }
                state.keyboard_step = 0;
            }
            state.next_keyboard_us = now_us + GENERATED_KEY_DWELL_US;
            break;

        case ACTION_ARMOR_E:
            if (state.keyboard_step == 0) {
                set_keyboard_report(0, KEY_E);
                state.keyboard_step = 1;
                state.next_keyboard_us = now_us + GENERATED_KEY_DWELL_US;
            } else {
                clear_keyboard_report();
                state.armor_armed = false;
                finish_action(now_us);
            }
            break;

        default:
            break;
    }
}

} // namespace

void apex_runtime_reset()
{
    const bool release_needed = runtime_initialized && !state.keys_released;
    state = ApexState{};
    runtime_initialized = true;
    for (size_t index = 0; index < apex_parameter_count(); ++index) {
        const apex_parameter_definition_t *definition = apex_parameter_at(index);
        if (definition != nullptr) {
            (void)apex_runtime_apply_parameter(definition->field_id,
                                               definition->default_value);
        }
    }
    if (release_needed) clear_keyboard_report();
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
            if ((pressed & mask) != 0) apex_runtime_on_keyboard_binding(bind_id, true, state.last_now_us);
            if ((released & mask) != 0) apex_runtime_on_keyboard_binding(bind_id, false, state.last_now_us);
        }
    }
    if (wheel > 0 && bind_matches("Wheel Up", state.bindings[8])) {
        apex_runtime_on_keyboard_binding(9, true, state.last_now_us);
    }
    if (state.armor_enabled && state.armor_armed && (released & (1u << 5)) != 0 &&
        state.stationary_reports >= state.armor_idle_reports) {
        request_one_shot(ACTION_ARMOR_E, state.last_now_us);
    }
    state.previous_buttons = buttons;
    if (state.lmb != previous_lmb || state.rmb != previous_rmb) mark_changed();
}

void apex_runtime_on_keyboard_binding(uint16_t bind_id, bool pressed, int64_t now_us)
{
    if (now_us >= 0) state.last_now_us = now_us;
    switch (bind_id) {
        case 1:
            state.e_action_held = pressed;
            if (pressed && state.e_action_enabled) start_background_if_idle(state.last_now_us);
            else if (!pressed && state.keyboard_action == ACTION_E_REPEAT) {
                cancel_current_action(state.last_now_us, true);
            }
            break;
        case 2:
            state.movement_held = pressed;
            if (pressed && state.sequence_enabled) {
                if (state.keyboard_action == ACTION_E_REPEAT) {
                    request_one_shot(ACTION_MOVEMENT, state.last_now_us);
                } else {
                    start_background_if_idle(state.last_now_us);
                }
            } else if (!pressed && state.keyboard_action == ACTION_MOVEMENT) {
                cancel_current_action(state.last_now_us, true);
            }
            break;
        case 3:
            if (pressed && state.jitter_enabled) {
                state.jitter_active = !state.jitter_active;
                mark_changed();
            }
            break;
        case 4:
            if (pressed && state.armor_enabled) {
                state.armor_armed = !state.armor_armed;
                mark_changed();
            }
            break;
        case 5:
            state.shift = pressed;
            break;
        case 6:
            state.e = pressed;
            if (pressed && state.quick_rope_enabled && state.shift) {
                request_one_shot(ACTION_ROPE, state.last_now_us);
            } else if (!pressed && state.armor_enabled && state.armor_armed &&
                       state.stationary_reports >= state.armor_idle_reports) {
                request_one_shot(ACTION_ARMOR_E, state.last_now_us);
            }
            break;
        case 7: state.space = pressed; break;
        case 8: state.w = pressed; break;
        case 9:
            if (pressed && state.superglide_enabled) {
                request_one_shot(ACTION_SUPERGLIDE, state.last_now_us);
            }
            break;
        default:
            break;
    }
    mark_changed();
}

void apex_runtime_on_physical_keyboard_binding(const char *label, bool pressed,
                                               int64_t now_us)
{
    if (label == nullptr || *label == '\0') return;
    for (uint16_t bind_id = 1; bind_id <= BINDING_COUNT; ++bind_id) {
        if (bind_matches(label, state.bindings[bind_id - 1])) {
            apex_runtime_on_keyboard_binding(bind_id, pressed, now_us);
        }
    }
}

void apex_runtime_tick(int64_t now_us)
{
    if (now_us < 0) return;
    state.last_now_us = now_us;
    if (state.keyboard_pending) return;
    if (state.pending_one_shot != ACTION_NONE) {
        const KeyboardAction requested = state.pending_one_shot;
        state.pending_one_shot = ACTION_NONE;
        request_one_shot(requested, now_us);
        if (state.keyboard_pending) return;
    }
    start_background_if_idle(now_us);
    if (state.keyboard_action == ACTION_NONE || now_us < state.next_keyboard_us) return;
    advance_keyboard_action(now_us);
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
