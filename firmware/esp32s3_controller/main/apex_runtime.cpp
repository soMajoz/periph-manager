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
    ACTION_ARMOR_TAB,
};

constexpr size_t MAX_BIND_BYTES = 48;
constexpr size_t BINDING_COUNT = 9;
constexpr uint8_t KEY_E = 0x08;
constexpr uint8_t KEY_W = 0x1A;
constexpr uint8_t KEY_C = 0x06;
constexpr uint8_t KEY_TAB = 0x2B;
constexpr uint8_t KEY_SPACE = 0x2C;
constexpr uint8_t MOD_LSHIFT = 0x02;
constexpr uint8_t MOUSE_LEFT = 0x01;
constexpr int64_t GENERATED_KEY_DWELL_US = 4000;
constexpr int64_t E_REPEAT_GAP_US = 5000;
constexpr int64_t ARMOR_START_DELAY_US = 10000;
constexpr int64_t JITTER_MIN_DELAY_US = 1000;
constexpr uint16_t JITTER_GAMEPAD_AMPLITUDE_MIN = 256;
constexpr uint16_t JITTER_GAMEPAD_AMPLITUDE_MAX = 16384;
constexpr uint16_t JITTER_GAMEPAD_DIRECTION_MS_MIN = 4;
constexpr uint16_t JITTER_GAMEPAD_DIRECTION_MS_MAX = 80;
constexpr uint8_t JITTER_GAMEPAD_RADIAL_SIZE_PERCENT_MIN = 5;
constexpr uint8_t JITTER_GAMEPAD_RADIAL_SIZE_PERCENT_MAX = 100;
constexpr uint8_t JITTER_GAMEPAD_RADIAL_INNER_PERCENT_MAX = 95;
constexpr int16_t JITTER_GAMEPAD_SAMPLE_RADIUS = 127;
constexpr uint32_t JITTER_GAMEPAD_SEQUENCE_SEED = 0x6D2B79F5u;
constexpr uint8_t JITTER_GAMEPAD_MODE_RADIAL_STICK = 0;
constexpr uint8_t JITTER_GAMEPAD_MODE_STEAM_MOUSE = 1;
constexpr uint8_t JITTER_STEAM_MOUSE_AMPLITUDE_MIN = 1;
constexpr uint8_t JITTER_STEAM_MOUSE_AMPLITUDE_MAX = 40;
constexpr uint8_t JITTER_STEAM_MOUSE_PULSE_MS_MIN = 1;
constexpr uint8_t JITTER_STEAM_MOUSE_PULSE_MS_MAX = 10;
constexpr uint16_t JITTER_STEAM_RATE_SCALE_PERCENT_MIN = 50;
constexpr uint16_t JITTER_STEAM_RATE_SCALE_PERCENT_MAX = 400;
constexpr size_t JITTER_STEAM_CHANNEL_COUNT = 5;
constexpr int8_t JITTER_STEAM_X[JITTER_STEAM_CHANNEL_COUNT] = {
    1, -1, -1, 1, 0,
};
constexpr int8_t JITTER_STEAM_Y[JITTER_STEAM_CHANNEL_COUNT] = {
    -1, -1, 1, 1, 1,
};
// These are the five deliberately different Hold-to-Repeat rates from the
// supplied Steam controllerconfig.vdf. Treat them as relative millisecond
// periods; the UI exposes a common scale because Steam's internal rate unit is
// not a relative-HID time unit.
constexpr uint16_t JITTER_STEAM_BASE_INTERVAL_MS[JITTER_STEAM_CHANNEL_COUNT] = {
    10, 11, 12, 13, 34,
};
/* XInput stick values are angular velocities. Each pseudo-random point in the
 * configured circle therefore remains active for one direction dwell and is
 * followed by its exact inverse for the same dwell. The camera returns to the
 * original center after every pair, while successive pairs cover different
 * directions and radii. Mouse-mode jitter does not read these controller-only
 * fields. */
constexpr int16_t ARMOR_MOVE_X[] = {-580, 0, 0, 0};
constexpr int16_t ARMOR_MOVE_Y[] = {14, 58, 108, 102};
constexpr int64_t ARMOR_GAP_US[] = {13000, 14000, 15000, 16000};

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
    bool joystick_output = false;
    bool armor_armed = false;
    bool lmb = false;
    bool rmb = false;
    bool shift = false;
    bool e = false;
    bool space = false;
    bool w = false;
    bool e_action_held = false;
    bool movement_held = false;
    uint16_t armor_idle_ms = 20;
    uint16_t gamepad_jitter_amplitude = 8192;
    uint16_t gamepad_jitter_direction_ms = 20;
    uint8_t gamepad_jitter_radial_size_percent = 100;
    uint8_t gamepad_jitter_radial_inner_percent = 50;
    uint8_t gamepad_jitter_mode = JITTER_GAMEPAD_MODE_STEAM_MOUSE;
    uint8_t steam_mouse_amplitude = 10;
    uint8_t steam_mouse_pulse_ms = 1;
    uint16_t steam_rate_scale_percent = 100;
    uint8_t resolution = 0;
    bool jitter_engaged = false;
    uint8_t jitter_step = 0;
    uint8_t gamepad_jitter_phase = 0;
    uint8_t jitter_cadence_index = 0;
    int16_t jitter_amplitude = 3;
    int64_t next_jitter_us = 0;
    uint32_t physical_mouse_generation = 0;
    uint32_t jitter_scheduler_seen_generation = 0;
    int16_t gamepad_jitter_x = 0;
    int16_t gamepad_jitter_y = 0;
    int16_t gamepad_jitter_pair_x = 0;
    int16_t gamepad_jitter_pair_y = 0;
    uint32_t gamepad_jitter_sequence = JITTER_GAMEPAD_SEQUENCE_SEED;
    bool gamepad_output_pending = false;
    int64_t steam_next_fire_us[JITTER_STEAM_CHANNEL_COUNT] = {};
    int16_t steam_position_x = 0;
    int16_t steam_position_y = 0;
    int64_t steam_next_position_us = 0;
    int16_t steam_neutral_x = 0;
    int16_t steam_neutral_y = 0;
    bool steam_neutral_pending = false;
    int64_t last_nonzero_mouse_us = 0;
    bool armor_active = false;
    uint8_t armor_step = 0;
    uint8_t armor_cadence_index = 0;
    int64_t next_armor_us = 0;
    uint8_t generated_mouse_buttons = 0;
    bool mouse_release_pending = false;
    int64_t mouse_release_due_us = 0;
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

bool jitter_gate_active()
{
    return state.jitter_enabled && state.jitter_active &&
           state.lmb && state.rmb && !state.armor_active &&
           state.keyboard_action != ACTION_ARMOR_TAB;
}

int16_t clamp_i16(int32_t value)
{
    if (value > INT16_MAX) return INT16_MAX;
    if (value < INT16_MIN) return INT16_MIN;
    return static_cast<int16_t>(value);
}

bool steam_mouse_mode()
{
    return state.joystick_output &&
           state.gamepad_jitter_mode == JITTER_GAMEPAD_MODE_STEAM_MOUSE;
}

void queue_steam_neutral()
{
    if (state.steam_position_x == 0 && state.steam_position_y == 0) return;
    state.steam_neutral_x = clamp_i16(
        static_cast<int32_t>(state.steam_neutral_x) - state.steam_position_x);
    state.steam_neutral_y = clamp_i16(
        static_cast<int32_t>(state.steam_neutral_y) - state.steam_position_y);
    state.steam_neutral_pending =
        state.steam_neutral_x != 0 || state.steam_neutral_y != 0;
    state.steam_position_x = 0;
    state.steam_position_y = 0;
    state.steam_next_position_us = 0;
}

void reset_jitter_schedule()
{
    // The relative bridge tracks a bounded virtual Steam position. Always
    // return that position to the exact center when the gate or mode changes.
    queue_steam_neutral();
    state.jitter_engaged = false;
    state.jitter_step = 0;
    state.gamepad_jitter_phase = 0;
    state.gamepad_jitter_pair_x = 0;
    state.gamepad_jitter_pair_y = 0;
    state.next_jitter_us = 0;
    memset(state.steam_next_fire_us, 0, sizeof(state.steam_next_fire_us));
    if (state.gamepad_jitter_x != 0 || state.gamepad_jitter_y != 0) {
        state.gamepad_jitter_x = 0;
        state.gamepad_jitter_y = 0;
        state.gamepad_output_pending = true;
    }
}

void engage_jitter(int64_t now_us)
{
    if (state.jitter_engaged) return;
    state.jitter_engaged = true;
    state.jitter_step = 0;
    state.gamepad_jitter_phase = 0;
    state.gamepad_jitter_pair_x = 0;
    state.gamepad_jitter_pair_y = 0;
    state.next_jitter_us = now_us;
    for (size_t channel = 0; channel < JITTER_STEAM_CHANNEL_COUNT;
         ++channel) {
        state.steam_next_fire_us[channel] = now_us;
    }
    state.steam_next_position_us = now_us;
}

uint32_t keyboard_gamepad_target_bits()
{
    uint32_t bits = 0;
    if ((state.keyboard_report[0] & MOD_LSHIFT) != 0U) {
        bits |= APEX_GAMEPAD_TARGET_SHIFT;
    }
    for (size_t index = 2; index < sizeof(state.keyboard_report); ++index) {
        switch (state.keyboard_report[index]) {
        case KEY_E: bits |= APEX_GAMEPAD_TARGET_E; break;
        case KEY_W: bits |= APEX_GAMEPAD_TARGET_W; break;
        case KEY_C: bits |= APEX_GAMEPAD_TARGET_CROUCH; break;
        case KEY_TAB: bits |= APEX_GAMEPAD_TARGET_TAB; break;
        case KEY_SPACE: bits |= APEX_GAMEPAD_TARGET_SPACE; break;
        default: break;
        }
    }
    return bits;
}

bool take_due_jitter_delta(int64_t now_us, int16_t *x, int16_t *y)
{
    if (x == nullptr || y == nullptr || !state.jitter_engaged ||
        !jitter_gate_active() || now_us < state.next_jitter_us) {
        return false;
    }
    if (state.jitter_step == 0) {
        *y = static_cast<int16_t>(1u + state.jitter_cadence_index % 3u);
        state.jitter_step = 1;
        state.next_jitter_us = now_us + JITTER_MIN_DELAY_US;
    } else if (state.jitter_step == 1) {
        state.jitter_amplitude = static_cast<int16_t>(3u +
            state.jitter_cadence_index % 3u);
        *x = static_cast<int16_t>(-state.jitter_amplitude);
        *y = state.jitter_amplitude;
        state.jitter_step = 2;
        state.next_jitter_us = now_us + JITTER_MIN_DELAY_US;
    } else {
        *x = state.jitter_amplitude;
        *y = static_cast<int16_t>(-state.jitter_amplitude);
        state.jitter_step = 1;
        ++state.jitter_cadence_index;
        state.next_jitter_us = now_us +
            static_cast<int64_t>(1u + state.jitter_cadence_index % 4u) * 1000;
    }
    return true;
}

uint32_t next_gamepad_jitter_sequence_word()
{
    uint32_t word = state.gamepad_jitter_sequence;
    word ^= word << 13U;
    word ^= word >> 17U;
    word ^= word << 5U;
    state.gamepad_jitter_sequence = word;
    return word;
}

int16_t decode_gamepad_jitter_sample(uint8_t raw)
{
    const int16_t sample = raw <= 127U
        ? static_cast<int16_t>(raw)
        : static_cast<int16_t>(static_cast<int16_t>(raw) - 256);
    return sample == -128 ? -127 : sample;
}

int16_t scale_gamepad_jitter_sample(int16_t sample, uint16_t radius)
{
    int32_t scaled = static_cast<int32_t>(sample) * radius;
    scaled += scaled >= 0 ? JITTER_GAMEPAD_SAMPLE_RADIUS / 2
                          : -JITTER_GAMEPAD_SAMPLE_RADIUS / 2;
    return static_cast<int16_t>(scaled / JITTER_GAMEPAD_SAMPLE_RADIUS);
}

void choose_gamepad_jitter_pair()
{
    const int16_t minimum_sample = static_cast<int16_t>(
        (static_cast<uint16_t>(JITTER_GAMEPAD_SAMPLE_RADIUS) *
         state.gamepad_jitter_radial_inner_percent + 99U) / 100U);
    const int32_t minimum_squared =
        static_cast<int32_t>(minimum_sample) * minimum_sample;
    constexpr int32_t kMaximumSquared =
        static_cast<int32_t>(JITTER_GAMEPAD_SAMPLE_RADIUS) *
        JITTER_GAMEPAD_SAMPLE_RADIUS;

    int16_t sample_x = JITTER_GAMEPAD_SAMPLE_RADIUS;
    int16_t sample_y = 0;
    bool accepted = false;
    for (uint8_t attempt = 0; attempt < 32U; ++attempt) {
        const uint32_t word = next_gamepad_jitter_sequence_word();
        const int16_t candidate_x = decode_gamepad_jitter_sample(
            static_cast<uint8_t>(word));
        const int16_t candidate_y = decode_gamepad_jitter_sample(
            static_cast<uint8_t>(word >> 8U));
        const int32_t squared =
            static_cast<int32_t>(candidate_x) * candidate_x +
            static_cast<int32_t>(candidate_y) * candidate_y;
        if (squared > 0 && squared <= kMaximumSquared &&
            squared >= minimum_squared) {
            sample_x = candidate_x;
            sample_y = candidate_y;
            accepted = true;
            break;
        }
    }
    if (!accepted) {
        const uint32_t word = next_gamepad_jitter_sequence_word();
        switch (word & 3U) {
            case 0U: sample_x = JITTER_GAMEPAD_SAMPLE_RADIUS; sample_y = 0; break;
            case 1U: sample_x = 0; sample_y = JITTER_GAMEPAD_SAMPLE_RADIUS; break;
            case 2U: sample_x = -JITTER_GAMEPAD_SAMPLE_RADIUS; sample_y = 0; break;
            default: sample_x = 0; sample_y = -JITTER_GAMEPAD_SAMPLE_RADIUS; break;
        }
    }

    const uint16_t outer_radius = static_cast<uint16_t>(
        (static_cast<uint32_t>(state.gamepad_jitter_amplitude) *
         state.gamepad_jitter_radial_size_percent + 50U) / 100U);
    state.gamepad_jitter_pair_x =
        scale_gamepad_jitter_sample(sample_x, outer_radius);
    state.gamepad_jitter_pair_y =
        scale_gamepad_jitter_sample(sample_y, outer_radius);
}

bool take_due_gamepad_jitter_delta(int64_t now_us, int16_t *x, int16_t *y)
{
    if (x == nullptr || y == nullptr || !state.jitter_engaged ||
        !jitter_gate_active() || now_us < state.next_jitter_us) {
        return false;
    }
    if (state.gamepad_jitter_phase == 0U) {
        choose_gamepad_jitter_pair();
        *x = state.gamepad_jitter_pair_x;
        *y = state.gamepad_jitter_pair_y;
    } else {
        *x = static_cast<int16_t>(-state.gamepad_jitter_pair_x);
        *y = static_cast<int16_t>(-state.gamepad_jitter_pair_y);
    }
    state.gamepad_jitter_phase ^= 1U;
    state.next_jitter_us = now_us +
        static_cast<int64_t>(state.gamepad_jitter_direction_ms) * 1000;
    return true;
}

int64_t steam_interval_us(size_t channel)
{
    const uint32_t scaled_ms =
        (static_cast<uint32_t>(JITTER_STEAM_BASE_INTERVAL_MS[channel]) *
         state.steam_rate_scale_percent + 50U) / 100U;
    return static_cast<int64_t>(scaled_ms == 0 ? 1U : scaled_ms) * 1000;
}

void advance_steam_channel(size_t channel, int64_t now_us)
{
    const int64_t interval_us = steam_interval_us(channel);
    int64_t next_us = state.steam_next_fire_us[channel] + interval_us;
    if (next_us <= now_us) {
        const int64_t missed = (now_us - next_us) / interval_us + 1;
        next_us += missed * interval_us;
    }
    state.steam_next_fire_us[channel] = next_us;
}

bool take_due_steam_mouse_delta(int64_t now_us, int16_t *x, int16_t *y)
{
    if (x == nullptr || y == nullptr || !state.jitter_engaged ||
        !jitter_gate_active() || !steam_mouse_mode() ||
        now_us < state.steam_next_position_us) {
        return false;
    }

    // MOUSE_POSITION in the supplied VDF names bounded positions around the
    // aim center, not additive motion. The bridge exposes a relative HID
    // mouse, so emit target-minus-previous: Windows may coalesce reports, but
    // their sum still lands on the latest bounded target instead of cancelling
    // every command with an immediate inverse.
    for (size_t attempt = 0; attempt < JITTER_STEAM_CHANNEL_COUNT; ++attempt) {
        size_t selected = JITTER_STEAM_CHANNEL_COUNT;
        int64_t earliest_us = INT64_MAX;
        for (size_t channel = 0; channel < JITTER_STEAM_CHANNEL_COUNT;
             ++channel) {
            if (state.steam_next_fire_us[channel] <= now_us &&
                state.steam_next_fire_us[channel] < earliest_us) {
                selected = channel;
                earliest_us = state.steam_next_fire_us[channel];
            }
        }
        if (selected == JITTER_STEAM_CHANNEL_COUNT) return false;

        const int16_t target_x = static_cast<int16_t>(
            static_cast<int16_t>(JITTER_STEAM_X[selected]) *
            state.steam_mouse_amplitude);
        const int16_t target_y = static_cast<int16_t>(
            static_cast<int16_t>(JITTER_STEAM_Y[selected]) *
            state.steam_mouse_amplitude);
        advance_steam_channel(selected, now_us);
        const int16_t delta_x = static_cast<int16_t>(
            target_x - state.steam_position_x);
        const int16_t delta_y = static_cast<int16_t>(
            target_y - state.steam_position_y);
        state.steam_position_x = target_x;
        state.steam_position_y = target_y;
        if (delta_x == 0 && delta_y == 0) continue;

        state.steam_next_position_us = now_us +
            static_cast<int64_t>(state.steam_mouse_pulse_ms) * 1000;
        *x = delta_x;
        *y = delta_y;
        return true;
    }
    return false;
}

uint8_t phase_for_action(KeyboardAction action)
{
    switch (action) {
        case ACTION_E_REPEAT: return PHASE_E;
        case ACTION_MOVEMENT: return PHASE_SEQUENCE;
        case ACTION_SUPERGLIDE: return PHASE_SUPERGLIDE;
        case ACTION_ROPE: return PHASE_ROPE;
        case ACTION_ARMOR_TAB: return PHASE_ARMOR;
        default: return PHASE_IDLE;
    }
}

uint8_t priority_for_action(KeyboardAction action)
{
    switch (action) {
        case ACTION_ARMOR_TAB: return 4;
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
    if (state.armor_active) return ACTION_NONE;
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
    if (state.armor_active && action != ACTION_ARMOR_TAB) return;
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

int16_t scale_armor_delta(int16_t delta)
{
    if (state.resolution == 0) return delta;
    const int32_t scaled = static_cast<int32_t>(delta) * 4;
    return static_cast<int16_t>((scaled + (scaled >= 0 ? 1 : -1)) / 3);
}

void start_armor(int64_t now_us)
{
    if (state.armor_active || state.joystick_output) return;
    state.pending_one_shot = ACTION_NONE;
    if (state.keyboard_action != ACTION_NONE || !state.keys_released ||
        !report_is_neutral()) {
        cancel_current_action(now_us, false);
    }
    state.armor_active = true;
    state.armor_step = 0;
    state.armor_cadence_index = 0;
    state.next_armor_us = now_us + ARMOR_START_DELAY_US;
    mark_changed();
}

void cancel_armor(int64_t now_us)
{
    const bool armor_keyboard_active = state.keyboard_action == ACTION_ARMOR_TAB ||
                                       state.pending_one_shot == ACTION_ARMOR_TAB;
    if (!state.armor_active && !armor_keyboard_active &&
        state.generated_mouse_buttons == 0) {
        return;
    }
    state.armor_active = false;
    state.armor_step = 0;
    state.next_armor_us = 0;
    if (state.generated_mouse_buttons != 0) {
        state.generated_mouse_buttons = 0;
        state.mouse_release_pending = true;
        state.mouse_release_due_us = now_us;
    }
    if (state.pending_one_shot == ACTION_ARMOR_TAB) {
        state.pending_one_shot = ACTION_NONE;
    }
    if (state.keyboard_action == ACTION_ARMOR_TAB) {
        cancel_current_action(now_us, true);
    }
    mark_changed();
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

        case ACTION_ARMOR_TAB:
            if (state.keyboard_step == 0) {
                set_keyboard_report(0, KEY_TAB);
                state.keyboard_step = 1;
                state.next_keyboard_us = now_us + GENERATED_KEY_DWELL_US;
            } else {
                clear_keyboard_report();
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
    const bool mouse_release_needed = runtime_initialized &&
                                      state.generated_mouse_buttons != 0;
    const bool gamepad_release_needed = runtime_initialized &&
        (keyboard_gamepad_target_bits() != 0U ||
         state.gamepad_jitter_x != 0 || state.gamepad_jitter_y != 0);
    const bool steam_release_needed = runtime_initialized &&
        (state.steam_position_x != 0 || state.steam_position_y != 0);
    const int16_t steam_release_x = steam_release_needed
        ? static_cast<int16_t>(-state.steam_position_x) : 0;
    const int16_t steam_release_y = steam_release_needed
        ? static_cast<int16_t>(-state.steam_position_y) : 0;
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
    if (mouse_release_needed) {
        state.mouse_release_pending = true;
        state.mouse_release_due_us = 0;
    }
    if (steam_release_needed) {
        state.steam_neutral_x = steam_release_x;
        state.steam_neutral_y = steam_release_y;
        state.steam_neutral_pending = true;
    }
    if (gamepad_release_needed) state.gamepad_output_pending = true;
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
        case 8:
            state.armor_enabled = parse_bool_value(value, state.armor_enabled);
            if (!state.armor_enabled) {
                state.armor_armed = false;
                cancel_armor(state.last_now_us);
            }
            break;
        case 9: state.sequence_enabled = parse_bool_value(value, state.sequence_enabled); break;
        case 10: state.superglide_enabled = parse_bool_value(value, state.superglide_enabled); break;
        case 11: state.quick_rope_enabled = parse_bool_value(value, state.quick_rope_enabled); break;
        case 21: {
            char *end = nullptr;
            const long idle = strtol(value, &end, 10);
            if (end == value || *end != '\0' || idle < 1 || idle > 1000) return false;
            state.armor_idle_ms = static_cast<uint16_t>(idle);
            break;
        }
        case 22:
            if (strcmp(value, "1920x1080") == 0) state.resolution = 0;
            else if (strcmp(value, "2560x1440") == 0) state.resolution = 1;
            else return false;
            break;
        case 23: {
            char *end = nullptr;
            const long amplitude = strtol(value, &end, 10);
            if (end == value || *end != '\0' ||
                amplitude < JITTER_GAMEPAD_AMPLITUDE_MIN ||
                amplitude > JITTER_GAMEPAD_AMPLITUDE_MAX) {
                return false;
            }
            state.gamepad_jitter_amplitude =
                static_cast<uint16_t>(amplitude);
            if (state.joystick_output) reset_jitter_schedule();
            break;
        }
        case 24: {
            char *end = nullptr;
            const long direction_ms = strtol(value, &end, 10);
            if (end == value || *end != '\0' ||
                direction_ms < JITTER_GAMEPAD_DIRECTION_MS_MIN ||
                direction_ms > JITTER_GAMEPAD_DIRECTION_MS_MAX) {
                return false;
            }
            state.gamepad_jitter_direction_ms =
                static_cast<uint16_t>(direction_ms);
            if (state.joystick_output) reset_jitter_schedule();
            break;
        }
        case 25: {
            char *end = nullptr;
            const long radial_size = strtol(value, &end, 10);
            if (end == value || *end != '\0' ||
                radial_size < JITTER_GAMEPAD_RADIAL_SIZE_PERCENT_MIN ||
                radial_size > JITTER_GAMEPAD_RADIAL_SIZE_PERCENT_MAX) {
                return false;
            }
            state.gamepad_jitter_radial_size_percent =
                static_cast<uint8_t>(radial_size);
            if (state.joystick_output) reset_jitter_schedule();
            break;
        }
        case 26: {
            char *end = nullptr;
            const long radial_inner = strtol(value, &end, 10);
            if (end == value || *end != '\0' || radial_inner < 0 ||
                radial_inner > JITTER_GAMEPAD_RADIAL_INNER_PERCENT_MAX) {
                return false;
            }
            state.gamepad_jitter_radial_inner_percent =
                static_cast<uint8_t>(radial_inner);
            if (state.joystick_output) reset_jitter_schedule();
            break;
        }
        case 27:
            if (strcmp(value, "radial_stick") == 0 || strcmp(value, "0") == 0) {
                state.gamepad_jitter_mode = JITTER_GAMEPAD_MODE_RADIAL_STICK;
            } else if (strcmp(value, "steam_mouse") == 0 ||
                       strcmp(value, "1") == 0) {
                state.gamepad_jitter_mode = JITTER_GAMEPAD_MODE_STEAM_MOUSE;
            } else {
                return false;
            }
            if (state.joystick_output) reset_jitter_schedule();
            break;
        case 28: {
            char *end = nullptr;
            const long amplitude = strtol(value, &end, 10);
            if (end == value || *end != '\0' ||
                amplitude < JITTER_STEAM_MOUSE_AMPLITUDE_MIN ||
                amplitude > JITTER_STEAM_MOUSE_AMPLITUDE_MAX) {
                return false;
            }
            state.steam_mouse_amplitude = static_cast<uint8_t>(amplitude);
            if (state.joystick_output) reset_jitter_schedule();
            break;
        }
        case 29: {
            char *end = nullptr;
            const long pulse_ms = strtol(value, &end, 10);
            if (end == value || *end != '\0' ||
                pulse_ms < JITTER_STEAM_MOUSE_PULSE_MS_MIN ||
                pulse_ms > JITTER_STEAM_MOUSE_PULSE_MS_MAX) {
                return false;
            }
            state.steam_mouse_pulse_ms = static_cast<uint8_t>(pulse_ms);
            if (state.joystick_output) reset_jitter_schedule();
            break;
        }
        case 30: {
            char *end = nullptr;
            const long rate_scale = strtol(value, &end, 10);
            if (end == value || *end != '\0' ||
                rate_scale < JITTER_STEAM_RATE_SCALE_PERCENT_MIN ||
                rate_scale > JITTER_STEAM_RATE_SCALE_PERCENT_MAX) {
                return false;
            }
            state.steam_rate_scale_percent =
                static_cast<uint16_t>(rate_scale);
            if (state.joystick_output) reset_jitter_schedule();
            break;
        }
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

void apex_runtime_set_joystick_output(bool enabled, int64_t now_us)
{
    if (now_us >= 0) state.last_now_us = now_us;
    if (state.joystick_output == enabled) return;
    state.joystick_output = enabled;
    if (enabled) cancel_armor(state.last_now_us);
    reset_jitter_schedule();
}

void apex_runtime_on_mouse_report(uint8_t buttons, int32_t dx, int32_t dy,
                                  int8_t wheel, int64_t now_us,
                                  int16_t *overlay_x, int16_t *overlay_y,
                                  bool joystick_output)
{
    int16_t jitter_x = 0;
    int16_t jitter_y = 0;
    apex_runtime_set_joystick_output(joystick_output, now_us);
    if (now_us >= 0) state.last_now_us = now_us;
    ++state.physical_mouse_generation;
    if (dx != 0 || dy != 0) {
        state.last_nonzero_mouse_us = state.last_now_us;
        cancel_armor(state.last_now_us);
    }
    const bool previous_lmb = state.lmb;
    const bool previous_rmb = state.rmb;
    const uint8_t pressed = buttons & static_cast<uint8_t>(~state.previous_buttons);
    const uint8_t released = state.previous_buttons & static_cast<uint8_t>(~buttons);
    state.lmb = (buttons & 1u) != 0;
    state.rmb = (buttons & 2u) != 0;
    if (!jitter_gate_active()) {
        reset_jitter_schedule();
    } else {
        engage_jitter(state.last_now_us);
        if (!joystick_output) {
            (void)take_due_jitter_delta(state.last_now_us,
                                        &jitter_x, &jitter_y);
        }
    }
    for (uint8_t button = 0; button < 8; ++button) {
        const uint8_t mask = static_cast<uint8_t>(1u << button);
        const char *label = mouse_button_label(button);
        if (label == nullptr) continue;
        for (uint16_t bind_id = 1; bind_id <= 2; ++bind_id) {
            if (!bind_matches(label, state.bindings[bind_id - 1])) continue;
            if ((pressed & mask) != 0) {
                apex_runtime_on_keyboard_binding(bind_id, true, state.last_now_us);
            }
            if ((released & mask) != 0) {
                apex_runtime_on_keyboard_binding(bind_id, false, state.last_now_us);
            }
        }
    }
    if (wheel > 0 && bind_matches("Wheel Up", state.bindings[8])) {
        apex_runtime_on_keyboard_binding(9, true, state.last_now_us);
    }
    state.previous_buttons = buttons;
    if (overlay_x != nullptr) *overlay_x = jitter_x;
    if (overlay_y != nullptr) *overlay_y = jitter_y;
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
                if (!state.jitter_active) {
                    reset_jitter_schedule();
                }
                mark_changed();
            }
            break;
        case 4:
            if (pressed && state.armor_enabled) {
                state.armor_armed = !state.armor_armed;
                if (!state.armor_armed) cancel_armor(state.last_now_us);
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
            } else if (!pressed && state.armor_enabled && state.armor_armed) {
                const int64_t idle_us = state.last_now_us >= state.last_nonzero_mouse_us
                    ? state.last_now_us - state.last_nonzero_mouse_us
                    : 0;
                if (idle_us >= static_cast<int64_t>(state.armor_idle_ms) * 1000) {
                    start_armor(state.last_now_us);
                }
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

bool apex_runtime_take_scheduled_mouse_output(int64_t now_us,
                                              ApexMouseOutput *output)
{
    if (output == nullptr || now_us < 0) return false;
    state.last_now_us = now_us;
    output->x = 0;
    output->y = 0;
    output->generated_buttons = state.generated_mouse_buttons;
    if (state.steam_neutral_pending) {
        output->x = state.steam_neutral_x;
        output->y = state.steam_neutral_y;
        state.steam_neutral_x = 0;
        state.steam_neutral_y = 0;
        state.steam_neutral_pending = false;
        return true;
    }
    if (state.mouse_release_pending && now_us >= state.mouse_release_due_us) {
        state.mouse_release_pending = false;
        output->generated_buttons = 0;
        return true;
    }
    if (state.armor_active) {
        if (now_us < state.next_armor_us) return false;
        const uint8_t step = state.armor_step;
        if (step % 3u == 0) {
            const size_t move_index = step / 3u;
            output->x = scale_armor_delta(ARMOR_MOVE_X[move_index]);
            output->y = scale_armor_delta(ARMOR_MOVE_Y[move_index]);
        } else if (step % 3u == 1) {
            state.generated_mouse_buttons = MOUSE_LEFT;
        } else {
            state.generated_mouse_buttons = 0;
        }
        output->generated_buttons = state.generated_mouse_buttons;

        ++state.armor_step;
        if (state.armor_step >= 12) {
            state.armor_active = false;
            state.next_armor_us = 0;
            request_one_shot(ACTION_ARMOR_TAB, now_us);
            mark_changed();
        } else {
            state.next_armor_us = now_us +
                ARMOR_GAP_US[state.armor_cadence_index %
                             (sizeof(ARMOR_GAP_US) / sizeof(ARMOR_GAP_US[0]))];
            ++state.armor_cadence_index;
        }
        return true;
    }
    if (!jitter_gate_active()) {
        state.jitter_scheduler_seen_generation = state.physical_mouse_generation;
        reset_jitter_schedule();
        return false;
    }
    engage_jitter(now_us);
    if (steam_mouse_mode()) {
        return take_due_steam_mouse_delta(now_us, &output->x, &output->y);
    }
    if (state.joystick_output) return false;
    if (state.jitter_scheduler_seen_generation != state.physical_mouse_generation) {
        // The physical report path already had first chance to carry a due
        // delta. Skip this scheduler pass so a 1000 Hz mouse never receives a
        // competing jitter stream; fallback starts only on a quiet pass.
        state.jitter_scheduler_seen_generation = state.physical_mouse_generation;
        return false;
    }
    return take_due_jitter_delta(now_us, &output->x, &output->y);
}

bool apex_runtime_take_gamepad_output(int64_t now_us,
                                      ApexGamepadOutput *output)
{
    if (output == nullptr || now_us < 0) return false;
    state.last_now_us = now_us;
    *output = ApexGamepadOutput{};

    bool changed = false;
    if (state.keyboard_pending) {
        state.keyboard_pending = false;
        changed = true;
    }

    if (!jitter_gate_active()) {
        reset_jitter_schedule();
    } else {
        engage_jitter(now_us);
        if (state.gamepad_jitter_mode == JITTER_GAMEPAD_MODE_RADIAL_STICK) {
            int16_t next_x = 0;
            int16_t next_y = 0;
            if (take_due_gamepad_jitter_delta(now_us, &next_x, &next_y)) {
                state.gamepad_jitter_x = next_x;
                state.gamepad_jitter_y = next_y;
                changed = true;
            }
        } else if (state.gamepad_jitter_x != 0 ||
                   state.gamepad_jitter_y != 0) {
            state.gamepad_jitter_x = 0;
            state.gamepad_jitter_y = 0;
            changed = true;
        }
    }

    if (state.gamepad_output_pending) {
        state.gamepad_output_pending = false;
        changed = true;
    }
    if (!changed) return false;

    /* Radial mode keeps generated stick motion as its own layer. Steam mode
     * deliberately publishes a neutral stick layer and routes its pattern as
     * separate relative mouse reports, just like the supplied VDF combines
     * XInput controls with mouse-position activators. */
    output->right_x = state.gamepad_jitter_x;
    output->right_y = static_cast<int16_t>(-state.gamepad_jitter_y);
    output->target_bits = keyboard_gamepad_target_bits();
    output->pending = true;
    return true;
}

uint8_t apex_runtime_generated_mouse_buttons()
{
    return state.generated_mouse_buttons;
}

void apex_runtime_cancel_generated_output(int64_t now_us)
{
    if (now_us >= 0) state.last_now_us = now_us;
    state.e_action_held = false;
    state.movement_held = false;
    cancel_armor(state.last_now_us);
    state.pending_one_shot = ACTION_NONE;
    if (state.keyboard_action != ACTION_NONE || !state.keys_released ||
        !report_is_neutral()) {
        cancel_current_action(state.last_now_us, false);
    }
    const bool buttons_changed = state.lmb || state.rmb ||
                                 state.previous_buttons != 0;
    state.lmb = false;
    state.rmb = false;
    state.previous_buttons = 0;
    reset_jitter_schedule();
    if (buttons_changed) mark_changed();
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
    snapshot->phase = state.armor_active
        ? static_cast<uint8_t>(PHASE_ARMOR)
        : state.phase;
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
