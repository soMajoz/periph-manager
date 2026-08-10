#include "ble_pairing_state.h"

#include <stddef.h>

enum {
    PM_BLE_PAIRING_HOLD_MS = 2000u,
    PM_BLE_OWNER_RESET_HOLD_MS = 5000u,
    PM_BLE_PAIRING_WINDOW_MS = 60000u,
};

static bool time_is_before(uint32_t now_ms, uint32_t deadline_ms) {
    return (int32_t)(now_ms - deadline_ms) < 0;
}

void pm_ble_pairing_open_window(pm_ble_pairing_state_t *state,
                                uint32_t now_ms) {
    if (state == NULL) {
        return;
    }
    state->window_deadline_ms = now_ms + PM_BLE_PAIRING_WINDOW_MS;
    state->window_active = true;
}

void pm_ble_pairing_init(pm_ble_pairing_state_t *state,
                         bool owner_present,
                         uint32_t now_ms) {
    if (state == NULL) {
        return;
    }

    state->pressed_since_ms = now_ms;
    state->window_deadline_ms = now_ms;
    state->tracking_press = false;
    state->short_action_fired = false;
    state->reset_action_fired = false;
    state->window_active = false;
    (void)owner_present;
}

pm_ble_pairing_action_t pm_ble_pairing_poll(pm_ble_pairing_state_t *state,
                                            bool button_pressed,
                                            bool owner_present,
                                            uint32_t now_ms) {
    uint32_t held_ms;

    if (state == NULL) {
        return PM_BLE_PAIRING_NONE;
    }

    if (state->window_active && !time_is_before(now_ms, state->window_deadline_ms)) {
        state->window_active = false;
    }
    if (owner_present && !state->reset_action_fired) {
        state->window_active = false;
    }

    if (!button_pressed) {
        state->tracking_press = false;
        state->short_action_fired = false;
        state->reset_action_fired = false;
        return PM_BLE_PAIRING_NONE;
    }

    if (!state->tracking_press) {
        state->pressed_since_ms = now_ms;
        state->tracking_press = true;
        state->short_action_fired = false;
        state->reset_action_fired = false;
        return PM_BLE_PAIRING_NONE;
    }

    held_ms = (uint32_t)(now_ms - state->pressed_since_ms);
    if (owner_present && !state->short_action_fired && !state->reset_action_fired &&
        held_ms >= PM_BLE_OWNER_RESET_HOLD_MS) {
        state->reset_action_fired = true;
        pm_ble_pairing_open_window(state, now_ms);
        return PM_BLE_PAIRING_RESET_OWNER_AND_OPEN;
    }

    if (!owner_present && !state->short_action_fired && !state->reset_action_fired &&
        held_ms >= PM_BLE_PAIRING_HOLD_MS) {
        state->short_action_fired = true;
        pm_ble_pairing_open_window(state, now_ms);
        return PM_BLE_PAIRING_OPEN_WINDOW;
    }

    return PM_BLE_PAIRING_NONE;
}

bool pm_ble_pairing_window_open(const pm_ble_pairing_state_t *state,
                                uint32_t now_ms) {
    return state != NULL && state->window_active &&
           time_is_before(now_ms, state->window_deadline_ms);
}
