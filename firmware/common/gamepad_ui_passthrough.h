#ifndef GAMEPAD_UI_PASSTHROUGH_H
#define GAMEPAD_UI_PASSTHROUGH_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool active;
    bool request_pending;
    bool requested_native;
} gamepad_ui_passthrough_t;

#ifdef __cplusplus
extern "C" {
#endif

void gamepad_ui_passthrough_init(gamepad_ui_passthrough_t *state);
bool gamepad_ui_passthrough_on_key_edge(
    gamepad_ui_passthrough_t *state, uint8_t usage, bool pressed,
    bool apex_active, bool joystick_configured);
bool gamepad_ui_passthrough_reconcile(
    gamepad_ui_passthrough_t *state, bool apex_active,
    bool joystick_configured);
bool gamepad_ui_passthrough_peek_request(
    const gamepad_ui_passthrough_t *state, bool *native);
void gamepad_ui_passthrough_complete_request(
    gamepad_ui_passthrough_t *state, bool native);
bool gamepad_ui_passthrough_active(
    const gamepad_ui_passthrough_t *state);

#ifdef __cplusplus
}
#endif

#endif
