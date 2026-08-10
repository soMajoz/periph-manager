#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool in_flight;
} pm_ble_notification_state_t;

void pm_ble_notification_reset(pm_ble_notification_state_t *state);
bool pm_ble_notification_try_begin(pm_ble_notification_state_t *state);
void pm_ble_notification_complete(pm_ble_notification_state_t *state);
void pm_ble_notification_finish_attempt(pm_ble_notification_state_t *state,
                                        bool accepted,
                                        bool same_connection);

#ifdef __cplusplus
}
#endif
