#include "gamepad_runtime.hpp"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace {

int8_t edge_sign(int32_t value)
{
    if (value > 0) return 1;
    if (value < 0) return -1;
    return 0;
}

bool physical_mouse_look_enabled(const pm_gamepad_mapping_t *mapping)
{
    if (mapping == nullptr) return false;
    for (uint8_t index = 0U; index < mapping->count; ++index) {
        if (mapping->entries[index].target == PM_GAMEPAD_TARGET_RS_VECTOR &&
            mapping->entries[index].source == PM_GAMEPAD_SOURCE_MOUSE_XY) {
            return true;
        }
    }
    return false;
}

void compose_left_stick_physical_priority(
    const pm_gamepad_state_t *physical,
    const pm_gamepad_state_t *generated,
    uint16_t radial_max,
    int16_t *out_x,
    int16_t *out_y)
{
    /* Generated movement sequences supplement real input; they must never
     * add the same direction twice. Select the physical value on every
     * occupied axis and use generated movement only where the user is
     * neutral. Keyboard movement is intentionally square-gated: W+A/W+D
     * must keep a full lateral component during an air strafe. The previous
     * radial normalization reduced both axes to about 70.7 percent. Mouse
     * menu movement has already been radially bounded by its translator. */
    const int16_t selected_x = physical->left_x != 0
        ? physical->left_x : generated->left_x;
    const int16_t selected_y = physical->left_y != 0
        ? physical->left_y : generated->left_y;
    const int32_t limit = static_cast<int32_t>(radial_max);
    const auto clamp_axis = [limit](int16_t value) {
        if (value > limit) return static_cast<int16_t>(limit);
        if (value < -limit) return static_cast<int16_t>(-limit);
        return value;
    };
    *out_x = clamp_axis(selected_x);
    *out_y = clamp_axis(selected_y);
}

void compose_symmetric_right_stick_overlay(
    int16_t physical_x,
    int16_t physical_y,
    int16_t overlay_x,
    int16_t overlay_y,
    uint16_t radial_max,
    int16_t *out_x,
    int16_t *out_y)
{
    int16_t base_x = 0;
    int16_t base_y = 0;
    pm_gamepad_radial_compose(
        physical_x, physical_y, 0, 0, radial_max, &base_x, &base_y);
    if ((overlay_x == 0 && overlay_y == 0) || radial_max == 0U) {
        *out_x = base_x;
        *out_y = base_y;
        return;
    }

    /* A normal radial clamp clips the outward jitter phase harder than its
     * opposite phase when the user is already moving the mouse. That creates
     * a non-zero average velocity and walks the camera away from its center.
     * Find one common Q15 scale that fits both +overlay and -overlay inside
     * the stick circle; consecutive bipolar phases then stay exactly centered
     * around physical input. */
    const int64_t limit_sq =
        static_cast<int64_t>(radial_max) * radial_max;
    uint32_t low = 0U;
    uint32_t high = 32768U;
    while (low < high) {
        const uint32_t candidate = (low + high + 1U) / 2U;
        const int32_t scaled_x = static_cast<int32_t>(
            static_cast<int64_t>(overlay_x) * candidate / 32768);
        const int32_t scaled_y = static_cast<int32_t>(
            static_cast<int64_t>(overlay_y) * candidate / 32768);
        const int64_t plus_x = static_cast<int32_t>(base_x) + scaled_x;
        const int64_t plus_y = static_cast<int32_t>(base_y) + scaled_y;
        const int64_t minus_x = static_cast<int32_t>(base_x) - scaled_x;
        const int64_t minus_y = static_cast<int32_t>(base_y) - scaled_y;
        const bool fits = plus_x * plus_x + plus_y * plus_y <= limit_sq &&
                          minus_x * minus_x + minus_y * minus_y <= limit_sq;
        if (fits) {
            low = candidate;
        } else {
            high = candidate - 1U;
        }
    }
    const int32_t fitted_x = static_cast<int32_t>(
        static_cast<int64_t>(overlay_x) * low / 32768);
    const int32_t fitted_y = static_cast<int32_t>(
        static_cast<int64_t>(overlay_y) * low / 32768);
    *out_x = static_cast<int16_t>(static_cast<int32_t>(base_x) + fitted_x);
    *out_y = static_cast<int16_t>(static_cast<int32_t>(base_y) + fitted_y);
}

void compose_from_physical(const gamepad_runtime_t *runtime,
                           const pm_gamepad_physical_t *input,
                           pm_gamepad_state_t *output)
{
    pm_gamepad_state_t physical = {};
    pm_gamepad_physical_t base_input = *input;
    if (runtime->inventory_layer_active) {
        /* Mouse buttons are owned exclusively by the Tab layout in this
         * layer. Keyboard mappings stay available for menu shortcuts. */
        base_input.mouse_buttons = 0U;
    }
    pm_gamepad_mapping_apply(&runtime->mapping, &base_input, &physical);
    if (runtime->inventory_layer_active) {
        pm_gamepad_state_t mouse = {};
        pm_gamepad_mapping_apply_inventory_mouse(
            &runtime->mapping, input->mouse_buttons, &mouse);
        physical.right_x = 0;
        physical.right_y = 0;
        if (runtime->physical_look_x != 0 ||
            runtime->physical_look_y != 0) {
            physical.left_x = runtime->physical_look_x;
            physical.left_y = runtime->physical_look_y;
        }
        physical.buttons1 |= mouse.buttons1;
        physical.buttons2 |= mouse.buttons2;
        physical.left_trigger = mouse.left_trigger;
        physical.right_trigger = mouse.right_trigger;
        pm_gamepad_radial_compose(
            physical.left_x, physical.left_y,
            mouse.left_x, mouse.left_y,
            runtime->mapping.radial_max,
            &physical.left_x, &physical.left_y);
        physical.right_x = mouse.right_x;
        physical.right_y = mouse.right_y;
    } else if (physical_mouse_look_enabled(&runtime->mapping)) {
        physical.right_x = runtime->physical_look_x;
        physical.right_y = runtime->physical_look_y;
    }
    output->buttons1 = static_cast<uint8_t>(
        physical.buttons1 | runtime->generated.buttons1);
    output->buttons2 = static_cast<uint8_t>(
        physical.buttons2 | runtime->generated.buttons2);
    output->left_trigger = pm_gamepad_saturating_add_u8(
        physical.left_trigger, runtime->generated.left_trigger);
    output->right_trigger = pm_gamepad_saturating_add_u8(
        physical.right_trigger, runtime->generated.right_trigger);
    compose_left_stick_physical_priority(
        &physical, &runtime->generated,
        runtime->mapping.radial_max,
        &output->left_x, &output->left_y);
    compose_symmetric_right_stick_overlay(
        physical.right_x, physical.right_y,
        runtime->generated.right_x, runtime->generated.right_y,
        runtime->mapping.radial_max,
        &output->right_x, &output->right_y);
}

void compose_effective(gamepad_runtime_t *runtime)
{
    compose_from_physical(runtime, &runtime->physical,
                          &runtime->effective);
}

bool publish_effective(gamepad_runtime_t *runtime)
{
    const pm_gamepad_state_t previous = runtime->effective;
    compose_effective(runtime);
    const bool released =
        (previous.buttons1 & static_cast<uint8_t>(~runtime->effective.buttons1)) != 0U ||
        (previous.buttons2 & static_cast<uint8_t>(~runtime->effective.buttons2)) != 0U ||
        previous.left_trigger > runtime->effective.left_trigger ||
        previous.right_trigger > runtime->effective.right_trigger ||
        (previous.left_x != 0 &&
         (runtime->effective.left_x == 0 ||
          (previous.left_x < 0) != (runtime->effective.left_x < 0))) ||
        (previous.left_y != 0 &&
         (runtime->effective.left_y == 0 ||
          (previous.left_y < 0) != (runtime->effective.left_y < 0))) ||
        (previous.right_x != 0 &&
         (runtime->effective.right_x == 0 ||
          (previous.right_x < 0) != (runtime->effective.right_x < 0))) ||
        (previous.right_y != 0 &&
         (runtime->effective.right_y == 0 ||
          (previous.right_y < 0) != (runtime->effective.right_y < 0)));
    if (released && !runtime->release_pending &&
        runtime->transition == GAMEPAD_RUNTIME_TRANSITION_NONE) {
        runtime->release_state = runtime->effective;
        runtime->release_pending = true;
    }
    return pm_gamepad_mailbox_publish(&runtime->mailbox,
                                      &runtime->effective, 0U);
}

void clear_inflight(gamepad_runtime_t *runtime)
{
    runtime->inflight = false;
    runtime->retry_pending = false;
    runtime->inflight_uses_mailbox = false;
    runtime->inflight_uses_release = false;
    memset(&runtime->inflight_frame, 0, sizeof(runtime->inflight_frame));
}

gamepad_runtime_tx_kind_t transition_kind(
    const gamepad_runtime_t *runtime)
{
    if (runtime->transition == GAMEPAD_RUNTIME_TRANSITION_TO_JOYSTICK) {
        switch (runtime->transition_stage) {
        case 0U: return GAMEPAD_RUNTIME_TX_MOUSE;
        case 1U: return GAMEPAD_RUNTIME_TX_KEYBOARD;
        case 2U:
        case 3U: return GAMEPAD_RUNTIME_TX_GAMEPAD;
        default: return GAMEPAD_RUNTIME_TX_NONE;
        }
    }
    if (runtime->transition == GAMEPAD_RUNTIME_TRANSITION_TO_MOUSE) {
        switch (runtime->transition_stage) {
        case 0U: return GAMEPAD_RUNTIME_TX_GAMEPAD;
        case 1U: return GAMEPAD_RUNTIME_TX_MOUSE;
        case 2U: return GAMEPAD_RUNTIME_TX_KEYBOARD;
        case 3U: return GAMEPAD_RUNTIME_TX_MOUSE;
        case 4U: return GAMEPAD_RUNTIME_TX_KEYBOARD;
        default: return GAMEPAD_RUNTIME_TX_NONE;
        }
    }
    return GAMEPAD_RUNTIME_TX_NONE;
}

bool transition_output_is_neutral(const gamepad_runtime_t *runtime)
{
    if (runtime->transition == GAMEPAD_RUNTIME_TRANSITION_TO_JOYSTICK) {
        return runtime->transition_stage <= 2U;
    }
    if (runtime->transition == GAMEPAD_RUNTIME_TRANSITION_TO_MOUSE) {
        return runtime->transition_stage <= 2U;
    }
    return false;
}

void advance_transition(gamepad_runtime_t *runtime)
{
    ++runtime->transition_stage;
    if ((runtime->transition == GAMEPAD_RUNTIME_TRANSITION_TO_JOYSTICK &&
         runtime->transition_stage > 3U) ||
        (runtime->transition == GAMEPAD_RUNTIME_TRANSITION_TO_MOUSE &&
         runtime->transition_stage > 4U)) {
        runtime->transition = GAMEPAD_RUNTIME_TRANSITION_NONE;
        runtime->transition_stage = 0U;
    }
}

bool prepare_gamepad_frame(gamepad_runtime_t *runtime,
                           gamepad_runtime_tx_frame_t *frame)
{
    pm_gamepad_state_t state = {};
    uint8_t flags = 0U;

    const bool use_release =
        runtime->transition == GAMEPAD_RUNTIME_TRANSITION_NONE &&
        !runtime->mailbox.barrier_pending && runtime->release_pending;
    if (use_release) {
        state = runtime->release_state;
        runtime->inflight_uses_release = true;
    } else {
        if (!pm_gamepad_mailbox_peek(&runtime->mailbox, &state, &flags)) {
            return false;
        }
        runtime->inflight_uses_mailbox = true;
    }
    if (!runtime->xinput_enabled) {
        flags |= PM_GAMEPAD_FRAME_FLAG_XINPUT_DISABLED;
    }
    if (!pm_gamepad_frame_encode(runtime->sequence, flags, &state,
                                 frame->gamepad_frame)) {
        runtime->inflight_uses_release = false;
        runtime->inflight_uses_mailbox = false;
        return false;
    }
    ++runtime->sequence;
    frame->kind = GAMEPAD_RUNTIME_TX_GAMEPAD;
    frame->safety_neutral =
        (flags & PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER) != 0U;
    return true;
}

} // namespace

void gamepad_runtime_init(gamepad_runtime_t *runtime, bool joystick)
{
    if (runtime == nullptr) return;
    memset(runtime, 0, sizeof(*runtime));
    apex_look_translator_init(&runtime->look_translator);
    pm_gamepad_mapping_defaults(&runtime->mapping);
    pm_gamepad_mailbox_init(&runtime->mailbox);
    runtime->xinput_enabled = true;
    const pm_gamepad_state_t neutral = {};
    (void)pm_gamepad_mailbox_publish(
        &runtime->mailbox, &neutral,
        PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER);
    runtime->mode = GAMEPAD_RUNTIME_MODE_MOUSE;
    if (joystick) {
        (void)gamepad_runtime_set_mode(runtime, true);
    }
}

bool gamepad_runtime_set_mode(gamepad_runtime_t *runtime, bool joystick)
{
    pm_gamepad_validation_t validation = {};
    gamepad_runtime_t candidate;
    const gamepad_runtime_mode_t requested = joystick
        ? GAMEPAD_RUNTIME_MODE_JOYSTICK
        : GAMEPAD_RUNTIME_MODE_MOUSE;
    const pm_gamepad_state_t neutral = {};

    if (runtime == nullptr ||
        !pm_gamepad_mapping_validate(&runtime->mapping, &validation)) {
        return false;
    }
    if (runtime->mode == requested) {
        return true;
    }

    candidate = *runtime;
    clear_inflight(&candidate);
    candidate.mode = requested;
    candidate.transition = joystick
        ? GAMEPAD_RUNTIME_TRANSITION_TO_JOYSTICK
        : GAMEPAD_RUNTIME_TRANSITION_TO_MOUSE;
    candidate.transition_stage = 0U;
    memset(&candidate.generated, 0, sizeof(candidate.generated));
    memset(&candidate.release_state, 0, sizeof(candidate.release_state));
    candidate.release_pending = false;
    candidate.keepalive_clock_known = false;
    candidate.last_keepalive_ms = 0U;
    candidate.physical.mouse_x = 0;
    candidate.physical.mouse_y = 0;
    candidate.physical.wheel_vertical = 0;
    candidate.physical.wheel_horizontal = 0;
    apex_look_translator_init(&candidate.look_translator);
    candidate.physical_look_x = 0;
    candidate.physical_look_y = 0;
    candidate.wheel_release_pending = false;
    candidate.inventory_layer_active = false;
    pm_gamepad_mailbox_init(&candidate.mailbox);
    if (!pm_gamepad_mailbox_publish(
            &candidate.mailbox, &neutral,
            PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER)) {
        return false;
    }
    if (joystick && !publish_effective(&candidate)) {
        return false;
    }
    *runtime = candidate;
    return true;
}

bool gamepad_runtime_set_mapping(gamepad_runtime_t *runtime,
                                 const pm_gamepad_mapping_t *mapping)
{
    pm_gamepad_validation_t validation = {};
    gamepad_runtime_t candidate;
    if (runtime == nullptr || mapping == nullptr ||
        !pm_gamepad_mapping_validate(mapping, &validation)) {
        return false;
    }
    candidate = *runtime;
    candidate.mapping = *mapping;
    if (candidate.mode == GAMEPAD_RUNTIME_MODE_JOYSTICK &&
        !publish_effective(&candidate)) {
        return false;
    }
    *runtime = candidate;
    return true;
}

bool gamepad_runtime_on_keyboard(gamepad_runtime_t *runtime,
                                 const pm_hid_keyboard_report_t *report,
                                 bool disconnect)
{
    if (runtime == nullptr || (!disconnect && report == nullptr)) {
        return false;
    }
    if (disconnect) {
        memset(&runtime->physical_keyboard, 0,
               sizeof(runtime->physical_keyboard));
    } else {
        runtime->physical_keyboard = *report;
    }
    runtime->physical.modifiers = runtime->physical_keyboard.bytes[0];
    memcpy(runtime->physical.keys, &runtime->physical_keyboard.bytes[2],
           sizeof(runtime->physical.keys));
    if (runtime->mode == GAMEPAD_RUNTIME_MODE_JOYSTICK) {
        (void)publish_effective(runtime);
    }
    return gamepad_runtime_legacy_passthrough_enabled(runtime);
}

bool gamepad_runtime_on_mouse(gamepad_runtime_t *runtime,
                              uint8_t buttons,
                              int32_t x, int32_t y,
                              int32_t wheel, int32_t pan,
                              bool disconnect)
{
    if (runtime == nullptr) return false;
    runtime->physical.mouse_buttons = disconnect ? 0U : buttons;
    if (runtime->mode == GAMEPAD_RUNTIME_MODE_JOYSTICK && !disconnect) {
        if (runtime->inventory_layer_active ||
            physical_mouse_look_enabled(&runtime->mapping)) {
            apex_look_translator_add(&runtime->look_translator, x, y);
        }
        if (wheel != 0) {
            runtime->physical.wheel_vertical = edge_sign(wheel);
            runtime->wheel_release_pending = true;
        }
        if (pan != 0) {
            runtime->physical.wheel_horizontal = edge_sign(pan);
            runtime->wheel_release_pending = true;
        }
    } else if (disconnect) {
        apex_look_translator_init(&runtime->look_translator);
        runtime->physical_look_x = 0;
        runtime->physical_look_y = 0;
        runtime->wheel_release_pending = false;
    }
    /* Relative mouse axes are accumulated by the 250 Hz translator. */
    runtime->physical.mouse_x = 0;
    runtime->physical.mouse_y = 0;
    if (disconnect) {
        runtime->physical.wheel_vertical = 0;
        runtime->physical.wheel_horizontal = 0;
    }
    if (runtime->mode == GAMEPAD_RUNTIME_MODE_JOYSTICK) {
        (void)publish_effective(runtime);
    }
    return gamepad_runtime_legacy_passthrough_enabled(runtime);
}

bool gamepad_runtime_set_generated_layer(gamepad_runtime_t *runtime,
                                         const pm_gamepad_state_t *generated)
{
    if (runtime == nullptr || generated == nullptr) return false;
    const bool changed = memcmp(&runtime->generated, generated,
                                sizeof(*generated)) != 0;
    if (changed && runtime->mode == GAMEPAD_RUNTIME_MODE_JOYSTICK &&
        runtime->transition == GAMEPAD_RUNTIME_TRANSITION_NONE &&
        !pm_gamepad_is_neutral(&runtime->generated) &&
        runtime->mailbox.latest_pending && !runtime->release_pending) {
        // Preserve the previous generated phase if it has not reached the
        // UART yet. This one bounded slot is enough because Apex advances at
        // most once per 1 ms frame while a D5 transfer is under 0.2 ms.
        runtime->release_state = runtime->mailbox.latest;
        runtime->release_pending = true;
    }
    runtime->generated = *generated;
    if (runtime->mode == GAMEPAD_RUNTIME_MODE_JOYSTICK) {
        return publish_effective(runtime);
    }
    return true;
}

bool gamepad_runtime_set_apex_layer(gamepad_runtime_t *runtime,
                                    const ApexGamepadOutput *output)
{
    pm_gamepad_physical_t sources = {};
    pm_gamepad_state_t generated = {};
    size_t key_index = 0;
    if (runtime == nullptr || output == nullptr || !output->pending ||
        (output->target_bits & ~static_cast<uint32_t>(
             APEX_GAMEPAD_TARGET_VALID_MASK)) != 0U) {
        return false;
    }

    const auto append_key = [&sources, &key_index](uint8_t usage) {
        if (key_index < PM_GAMEPAD_PHYSICAL_KEY_SLOTS) {
            sources.keys[key_index++] = usage;
        }
    };
    if ((output->target_bits & APEX_GAMEPAD_TARGET_E) != 0U) {
        append_key(PM_GAMEPAD_SOURCE_KEY_E);
    }
    if ((output->target_bits & APEX_GAMEPAD_TARGET_W) != 0U) {
        append_key(PM_GAMEPAD_SOURCE_KEY_W);
    }
    if ((output->target_bits & APEX_GAMEPAD_TARGET_TAB) != 0U) {
        append_key(PM_GAMEPAD_SOURCE_KEY_TAB);
    }
    if ((output->target_bits & APEX_GAMEPAD_TARGET_SPACE) != 0U) {
        append_key(PM_GAMEPAD_SOURCE_KEY_SPACE);
    }
    if ((output->target_bits & APEX_GAMEPAD_TARGET_CROUCH) != 0U) {
        sources.modifiers |= 1U <<
            (PM_GAMEPAD_SOURCE_KEY_LEFT_CTRL - 0xE0U);
    }
    if ((output->target_bits & APEX_GAMEPAD_TARGET_SHIFT) != 0U) {
        sources.modifiers |= 1U <<
            (PM_GAMEPAD_SOURCE_KEY_LEFT_SHIFT - 0xE0U);
    }

    pm_gamepad_mapping_apply(&runtime->mapping, &sources, &generated);
    return gamepad_runtime_set_generated_layer(runtime, &generated);
}

bool gamepad_runtime_set_inventory_layer(gamepad_runtime_t *runtime,
                                         bool active)
{
    if (runtime == nullptr ||
        runtime->mode != GAMEPAD_RUNTIME_MODE_JOYSTICK) {
        return false;
    }
    if (runtime->inventory_layer_active == active) return true;
    runtime->inventory_layer_active = active;
    memset(&runtime->generated, 0, sizeof(runtime->generated));
    apex_look_translator_init(&runtime->look_translator);
    runtime->physical_look_x = 0;
    runtime->physical_look_y = 0;
    runtime->wheel_release_pending = false;
    return publish_effective(runtime);
}

bool gamepad_runtime_set_xinput_enabled(gamepad_runtime_t *runtime,
                                        bool enabled)
{
    if (runtime == nullptr) return false;
    if (runtime->xinput_enabled == enabled) return true;

    const pm_gamepad_state_t neutral = {};
    gamepad_runtime_t candidate = *runtime;
    clear_inflight(&candidate);
    candidate.xinput_enabled = enabled;
    candidate.release_pending = false;
    memset(&candidate.release_state, 0, sizeof(candidate.release_state));
    pm_gamepad_mailbox_init(&candidate.mailbox);
    if (!pm_gamepad_mailbox_publish(
            &candidate.mailbox, &neutral,
            PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER)) {
        return false;
    }
    // The barrier is deliberately the only immediately queued state. After
    // re-enumeration the normal 20 ms keepalive republishes the current
    // physical state in Joystick mode; Mouse mode remains neutral.
    candidate.keepalive_clock_known = false;
    candidate.last_keepalive_ms = 0U;
    *runtime = candidate;
    return true;
}

bool gamepad_runtime_legacy_passthrough_enabled(
    const gamepad_runtime_t *runtime)
{
    return runtime != nullptr &&
           runtime->mode == GAMEPAD_RUNTIME_MODE_MOUSE &&
           runtime->transition == GAMEPAD_RUNTIME_TRANSITION_NONE;
}

bool gamepad_runtime_has_pending_tx(const gamepad_runtime_t *runtime)
{
    return runtime != nullptr &&
        (runtime->retry_pending || runtime->inflight ||
         runtime->transition != GAMEPAD_RUNTIME_TRANSITION_NONE ||
         runtime->mailbox.barrier_pending ||
         runtime->mailbox.latest_pending ||
         runtime->release_pending ||
         runtime->mailbox.inflight_slot != PM_GAMEPAD_MAILBOX_SLOT_NONE);
}

bool gamepad_runtime_service(gamepad_runtime_t *runtime, uint32_t now_ms)
{
    bool publish = false;
    int16_t look_x = 0;
    int16_t look_y = 0;

    if (runtime == nullptr ||
        runtime->transition != GAMEPAD_RUNTIME_TRANSITION_NONE) {
        return false;
    }
    if (runtime->mode == GAMEPAD_RUNTIME_MODE_MOUSE) {
        if (runtime->xinput_enabled) return false;
        if (!runtime->keepalive_clock_known) {
            runtime->last_keepalive_ms = now_ms;
            runtime->keepalive_clock_known = true;
            return false;
        }
        if (static_cast<uint32_t>(now_ms - runtime->last_keepalive_ms) <
            GAMEPAD_RUNTIME_PRESENCE_KEEPALIVE_MS) {
            return false;
        }
        runtime->last_keepalive_ms = now_ms;
        const pm_gamepad_state_t neutral = {};
        return pm_gamepad_mailbox_publish(
            &runtime->mailbox, &neutral, 0U);
    }
    if (apex_look_translator_service(
            &runtime->look_translator, now_ms,
            runtime->mapping.sensitivity_q8_8, &look_x, &look_y)) {
        if ((runtime->mapping.flags & PM_GAMEPAD_TUNING_INVERT_X) != 0U) {
            look_x = static_cast<int16_t>(-look_x);
        }
        if ((runtime->mapping.flags & PM_GAMEPAD_TUNING_INVERT_Y) != 0U) {
            look_y = static_cast<int16_t>(-look_y);
        }
        publish = look_x != runtime->physical_look_x ||
                  look_y != runtime->physical_look_y;
        runtime->physical_look_x = look_x;
        runtime->physical_look_y = look_y;
        if (runtime->wheel_release_pending) {
            runtime->physical.wheel_vertical = 0;
            runtime->physical.wheel_horizontal = 0;
            runtime->wheel_release_pending = false;
            publish = true;
        }
    }
    if (!runtime->keepalive_clock_known) {
        runtime->last_keepalive_ms = now_ms;
        runtime->keepalive_clock_known = true;
        return publish ? publish_effective(runtime) : false;
    }
    if (static_cast<uint32_t>(now_ms - runtime->last_keepalive_ms) >=
        GAMEPAD_RUNTIME_KEEPALIVE_MS) {
        runtime->last_keepalive_ms = now_ms;
        publish = true;
    }
    return publish ? publish_effective(runtime) : false;
}

bool gamepad_runtime_take_tx_frame(gamepad_runtime_t *runtime,
                                   gamepad_runtime_tx_frame_t *frame)
{
    gamepad_runtime_tx_kind_t kind;
    gamepad_runtime_tx_frame_t prepared = {};

    if (runtime == nullptr || frame == nullptr) return false;
    if (runtime->inflight) {
        if (!runtime->retry_pending) return false;
        runtime->retry_pending = false;
        *frame = runtime->inflight_frame;
        return true;
    }

    kind = transition_kind(runtime);
    if (kind == GAMEPAD_RUNTIME_TX_NONE) {
        if (!runtime->mailbox.barrier_pending &&
            !runtime->mailbox.latest_pending &&
            runtime->mailbox.inflight_slot == PM_GAMEPAD_MAILBOX_SLOT_NONE) {
            return false;
        }
        kind = GAMEPAD_RUNTIME_TX_GAMEPAD;
    }
    prepared.kind = kind;
    prepared.safety_neutral = transition_output_is_neutral(runtime);
    if (kind == GAMEPAD_RUNTIME_TX_GAMEPAD) {
        if (!prepare_gamepad_frame(runtime, &prepared)) return false;
    } else if (kind == GAMEPAD_RUNTIME_TX_MOUSE) {
        if (!prepared.safety_neutral) {
            prepared.mouse_buttons = runtime->physical.mouse_buttons;
        }
    } else if (kind == GAMEPAD_RUNTIME_TX_KEYBOARD) {
        if (!prepared.safety_neutral) {
            prepared.keyboard = runtime->physical_keyboard;
        }
    }

    ++runtime->next_output_token;
    if (runtime->next_output_token == 0U) ++runtime->next_output_token;
    prepared.token = runtime->next_output_token;
    runtime->inflight_frame = prepared;
    runtime->inflight = true;
    *frame = prepared;
    return true;
}

bool gamepad_runtime_complete_tx_frame(gamepad_runtime_t *runtime,
                                       uint32_t token, bool success)
{
    if (runtime == nullptr || !runtime->inflight ||
        runtime->inflight_frame.token != token) {
        return false;
    }
    if (!success) {
        runtime->retry_pending = true;
        return true;
    }

    if (runtime->inflight_uses_mailbox) {
        (void)pm_gamepad_mailbox_mark_sent(&runtime->mailbox);
    }
    if (runtime->inflight_uses_release) {
        runtime->release_pending = false;
    }
    if (runtime->transition != GAMEPAD_RUNTIME_TRANSITION_NONE) {
        advance_transition(runtime);
    }
    clear_inflight(runtime);
    return true;
}
