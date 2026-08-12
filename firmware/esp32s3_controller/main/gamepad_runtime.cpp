#include "gamepad_runtime.hpp"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace {

int16_t accumulate_i16(int16_t current, int32_t delta)
{
    const int64_t value = static_cast<int64_t>(current) + delta;
    if (value > INT16_MAX) return INT16_MAX;
    if (value < INT16_MIN) return INT16_MIN;
    return static_cast<int16_t>(value);
}

int8_t edge_sign(int32_t value)
{
    if (value > 0) return 1;
    if (value < 0) return -1;
    return 0;
}

void compose_from_physical(const gamepad_runtime_t *runtime,
                           const pm_gamepad_physical_t *input,
                           pm_gamepad_state_t *output)
{
    pm_gamepad_state_t physical = {};
    pm_gamepad_mapping_apply(&runtime->mapping, input, &physical);
    if (runtime->inventory_layer_active) {
        int16_t cursor_x = 0;
        int16_t cursor_y = 0;
        pm_gamepad_mapping_mouse_vector(
            &runtime->mapping, input->mouse_x, input->mouse_y,
            &cursor_x, &cursor_y);
        physical.right_x = 0;
        physical.right_y = 0;
        if (cursor_x != 0 || cursor_y != 0) {
            physical.left_x = cursor_x;
            physical.left_y = cursor_y;
        }
        physical.left_trigger = 0;
        physical.right_trigger = 0;
        if ((input->mouse_buttons & 0x01U) != 0U) {
            physical.buttons2 |= PM_GAMEPAD_B2_A;
        }
        if ((input->mouse_buttons & 0x02U) != 0U) {
            physical.buttons2 |= PM_GAMEPAD_B2_B;
        }
    }
    output->buttons1 = static_cast<uint8_t>(
        physical.buttons1 | runtime->generated.buttons1);
    output->buttons2 = static_cast<uint8_t>(
        physical.buttons2 | runtime->generated.buttons2);
    output->left_trigger = pm_gamepad_saturating_add_u8(
        physical.left_trigger, runtime->generated.left_trigger);
    output->right_trigger = pm_gamepad_saturating_add_u8(
        physical.right_trigger, runtime->generated.right_trigger);
    pm_gamepad_radial_compose(
        physical.left_x, physical.left_y,
        runtime->generated.left_x, runtime->generated.left_y,
        runtime->mapping.radial_max,
        &output->left_x, &output->left_y);
    pm_gamepad_radial_compose(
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

    const bool use_mouse_transient =
        runtime->transition == GAMEPAD_RUNTIME_TRANSITION_NONE &&
        !runtime->mailbox.barrier_pending &&
        runtime->mouse_transient_pending;
    const bool use_release =
        !use_mouse_transient &&
        runtime->transition == GAMEPAD_RUNTIME_TRANSITION_NONE &&
        !runtime->mailbox.barrier_pending && runtime->release_pending;
    if (use_mouse_transient) {
        /* A transient frame is an overlay, not a full controller snapshot.
         * Physical buttons/keys and generated Apex state already live in the
         * regular base mailbox. Keeping them out of this frame lets RP2040
         * refresh jitter while retaining only the relative mouse vector. */
        pm_gamepad_physical_t accumulated = {};
        accumulated.mouse_x = runtime->pending_mouse_x;
        accumulated.mouse_y = runtime->pending_mouse_y;
        accumulated.wheel_vertical = runtime->pending_wheel_vertical;
        accumulated.wheel_horizontal = runtime->pending_wheel_horizontal;
        pm_gamepad_mapping_apply(&runtime->mapping, &accumulated, &state);
        if (runtime->inventory_layer_active) {
            state.left_x = state.right_x;
            state.left_y = state.right_y;
            state.right_x = 0;
            state.right_y = 0;
            state.left_trigger = 0;
            state.right_trigger = 0;
        }
        flags = PM_GAMEPAD_FRAME_FLAG_TRANSIENT;
    } else if (use_release) {
        state = runtime->release_state;
        runtime->inflight_uses_release = true;
    } else {
        if (!pm_gamepad_mailbox_peek(&runtime->mailbox, &state, &flags)) {
            return false;
        }
        runtime->inflight_uses_mailbox = true;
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
    if (use_mouse_transient) {
        runtime->pending_mouse_x = 0;
        runtime->pending_mouse_y = 0;
        runtime->pending_wheel_vertical = 0;
        runtime->pending_wheel_horizontal = 0;
        runtime->mouse_transient_pending = false;
    }
    return true;
}

} // namespace

void gamepad_runtime_init(gamepad_runtime_t *runtime, bool joystick)
{
    if (runtime == nullptr) return;
    memset(runtime, 0, sizeof(*runtime));
    pm_gamepad_mapping_defaults(&runtime->mapping);
    pm_gamepad_mailbox_init(&runtime->mailbox);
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
    candidate.pending_mouse_x = 0;
    candidate.pending_mouse_y = 0;
    candidate.pending_wheel_vertical = 0;
    candidate.pending_wheel_horizontal = 0;
    candidate.mouse_transient_pending = false;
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
        runtime->pending_mouse_x = accumulate_i16(
            runtime->pending_mouse_x, x);
        runtime->pending_mouse_y = accumulate_i16(
            runtime->pending_mouse_y, y);
        runtime->pending_wheel_vertical = edge_sign(
            static_cast<int32_t>(runtime->pending_wheel_vertical) +
            edge_sign(wheel));
        runtime->pending_wheel_horizontal = edge_sign(
            static_cast<int32_t>(runtime->pending_wheel_horizontal) +
            edge_sign(pan));
        runtime->mouse_transient_pending =
            runtime->pending_mouse_x != 0 ||
            runtime->pending_mouse_y != 0 ||
            runtime->pending_wheel_vertical != 0 ||
            runtime->pending_wheel_horizontal != 0;
    } else if (disconnect) {
        runtime->pending_mouse_x = 0;
        runtime->pending_mouse_y = 0;
        runtime->pending_wheel_vertical = 0;
        runtime->pending_wheel_horizontal = 0;
        runtime->mouse_transient_pending = false;
    }
    /* Relative mouse axes live only in the accumulator above.  Keeping them
     * out of the latest-state mailbox prevents a following zero report from
     * erasing motion before D5 is transmitted. */
    runtime->physical.mouse_x = 0;
    runtime->physical.mouse_y = 0;
    runtime->physical.wheel_vertical = 0;
    runtime->physical.wheel_horizontal = 0;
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
    pm_gamepad_radial_compose(
        generated.right_x, generated.right_y,
        output->right_x, output->right_y,
        runtime->mapping.radial_max,
        &generated.right_x, &generated.right_y);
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
    runtime->pending_mouse_x = 0;
    runtime->pending_mouse_y = 0;
    runtime->pending_wheel_vertical = 0;
    runtime->pending_wheel_horizontal = 0;
    runtime->mouse_transient_pending = false;
    return publish_effective(runtime);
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
         runtime->mouse_transient_pending ||
         runtime->release_pending ||
         runtime->mailbox.inflight_slot != PM_GAMEPAD_MAILBOX_SLOT_NONE);
}

bool gamepad_runtime_service(gamepad_runtime_t *runtime, uint32_t now_ms)
{
    if (runtime == nullptr ||
        runtime->mode != GAMEPAD_RUNTIME_MODE_JOYSTICK ||
        runtime->transition != GAMEPAD_RUNTIME_TRANSITION_NONE) {
        return false;
    }
    if (!runtime->keepalive_clock_known) {
        runtime->last_keepalive_ms = now_ms;
        runtime->keepalive_clock_known = true;
        return false;
    }
    if (static_cast<uint32_t>(now_ms - runtime->last_keepalive_ms) <
        GAMEPAD_RUNTIME_KEEPALIVE_MS) {
        return false;
    }
    runtime->last_keepalive_ms = now_ms;
    return publish_effective(runtime);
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
