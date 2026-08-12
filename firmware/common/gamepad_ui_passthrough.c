#include "gamepad_ui_passthrough.h"

#include <string.h>

enum {
    KEY_ESCAPE = 0x29,
    KEY_TAB = 0x2b,
};

static bool desired_native(const gamepad_ui_passthrough_t *state)
{
    return state->request_pending ? state->requested_native : state->active;
}

static bool request(gamepad_ui_passthrough_t *state, bool native)
{
    if (state == NULL) return false;
    if (!state->request_pending && state->active == native) return false;
    state->request_pending = true;
    state->requested_native = native;
    return true;
}

void gamepad_ui_passthrough_init(gamepad_ui_passthrough_t *state)
{
    if (state != NULL) memset(state, 0, sizeof(*state));
}

bool gamepad_ui_passthrough_on_key_edge(
    gamepad_ui_passthrough_t *state, uint8_t usage, bool pressed,
    bool apex_active, bool joystick_configured)
{
    if (state == NULL || pressed || !apex_active ||
        !joystick_configured) {
        return false;
    }
    if (usage == KEY_TAB) {
        return request(state, !desired_native(state));
    }
    if (usage == KEY_ESCAPE && desired_native(state)) {
        return request(state, false);
    }
    return false;
}

bool gamepad_ui_passthrough_reconcile(
    gamepad_ui_passthrough_t *state, bool apex_active,
    bool joystick_configured)
{
    if (state == NULL || (apex_active && joystick_configured)) {
        return false;
    }
    return request(state, false);
}

bool gamepad_ui_passthrough_peek_request(
    const gamepad_ui_passthrough_t *state, bool *native)
{
    if (state == NULL || native == NULL || !state->request_pending) {
        return false;
    }
    *native = state->requested_native;
    return true;
}

void gamepad_ui_passthrough_complete_request(
    gamepad_ui_passthrough_t *state, bool native)
{
    if (state == NULL || !state->request_pending ||
        state->requested_native != native) {
        return;
    }
    state->active = native;
    state->request_pending = false;
}

bool gamepad_ui_passthrough_active(
    const gamepad_ui_passthrough_t *state)
{
    return state != NULL && state->active;
}
