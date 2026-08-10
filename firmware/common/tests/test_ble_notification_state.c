#include "ble_notification_state.h"

#include <assert.h>

static void synchronous_notify_success(pm_ble_notification_state_t *state) {
    assert(pm_ble_notification_try_begin(state));
    assert(state->in_flight);

    /* NimBLE reports NOTIFY_TX before ble_gatts_notify_custom returns. */
    pm_ble_notification_complete(state);
    pm_ble_notification_finish_attempt(state, true, true);

    assert(!state->in_flight);
    assert(pm_ble_notification_try_begin(state));
}

static void asynchronous_notify_success(pm_ble_notification_state_t *state) {
    pm_ble_notification_reset(state);
    assert(pm_ble_notification_try_begin(state));
    pm_ble_notification_finish_attempt(state, true, true);
    assert(state->in_flight);
    pm_ble_notification_complete(state);
    assert(!state->in_flight);
}

static void rejected_or_disconnected_attempt_is_released(pm_ble_notification_state_t *state) {
    pm_ble_notification_reset(state);
    assert(pm_ble_notification_try_begin(state));
    pm_ble_notification_finish_attempt(state, false, true);
    assert(!state->in_flight);

    assert(pm_ble_notification_try_begin(state));
    pm_ble_notification_finish_attempt(state, true, false);
    assert(!state->in_flight);
}

int main(void) {
    pm_ble_notification_state_t state = {0};
    synchronous_notify_success(&state);
    asynchronous_notify_success(&state);
    rejected_or_disconnected_attempt_is_released(&state);
    return 0;
}
