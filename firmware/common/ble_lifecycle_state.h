#ifndef PM_BLE_LIFECYCLE_STATE_H
#define PM_BLE_LIFECYCLE_STATE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PM_BLE_USB_STARTING = 0,
    PM_BLE_USB_STABLE = 1,
    PM_BLE_USB_ROOT_RECOVERY = 2,
    PM_BLE_USB_ENDPOINT_MEMORY_FAILURE = 3,
} pm_ble_usb_state_t;

typedef enum {
    PM_BLE_RADIO_OFF = 0,
    PM_BLE_RADIO_START = 1,
    PM_BLE_RADIO_KEEP = 2,
    PM_BLE_RADIO_STOP = 3,
    PM_BLE_RADIO_STOP_AND_REQUEST_USB_RECOVERY = 4,
} pm_ble_radio_action_t;

typedef struct {
    bool radio_running;
} pm_ble_lifecycle_state_t;

void pm_ble_lifecycle_init(pm_ble_lifecycle_state_t *state);
pm_ble_radio_action_t pm_ble_lifecycle_poll(pm_ble_lifecycle_state_t *state,
                                            pm_ble_usb_state_t usb_state);

#ifdef __cplusplus
}
#endif

#endif
