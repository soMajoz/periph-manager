#include "ble_notification_state.h"

void pm_ble_notification_reset(pm_ble_notification_state_t *state) {
    if (state != 0) state->in_flight = false;
}

bool pm_ble_notification_try_begin(pm_ble_notification_state_t *state) {
    if (state == 0 || state->in_flight) return false;
    state->in_flight = true;
    return true;
}

void pm_ble_notification_complete(pm_ble_notification_state_t *state) {
    if (state != 0) state->in_flight = false;
}

void pm_ble_notification_finish_attempt(pm_ble_notification_state_t *state,
                                        bool accepted,
                                        bool same_connection) {
    if (state == 0) return;
    if (!accepted || !same_connection) state->in_flight = false;
}
