#include "ble_lifecycle_state.h"

#include <stddef.h>

void pm_ble_lifecycle_init(pm_ble_lifecycle_state_t *state) {
    if (state != NULL) {
        state->radio_running = false;
    }
}

pm_ble_radio_action_t pm_ble_lifecycle_poll(pm_ble_lifecycle_state_t *state,
                                            pm_ble_usb_state_t usb_state) {
    if (state == NULL) {
        return PM_BLE_RADIO_OFF;
    }

    if (usb_state == PM_BLE_USB_ENDPOINT_MEMORY_FAILURE) {
        state->radio_running = false;
        return PM_BLE_RADIO_STOP_AND_REQUEST_USB_RECOVERY;
    }
    if (usb_state == PM_BLE_USB_ROOT_RECOVERY || usb_state == PM_BLE_USB_STARTING) {
        if (state->radio_running) {
            state->radio_running = false;
            return PM_BLE_RADIO_STOP;
        }
        return PM_BLE_RADIO_OFF;
    }
    if (usb_state == PM_BLE_USB_STABLE) {
        if (!state->radio_running) {
            state->radio_running = true;
            return PM_BLE_RADIO_START;
        }
        return PM_BLE_RADIO_KEEP;
    }
    return state->radio_running ? PM_BLE_RADIO_KEEP : PM_BLE_RADIO_OFF;
}
