#include "ble_lifecycle_state.h"

#include <assert.h>

static void radio_starts_only_after_usb_is_stable(void) {
    pm_ble_lifecycle_state_t state;
    pm_ble_lifecycle_init(&state);

    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_STARTING) == PM_BLE_RADIO_OFF);
    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_STABLE) == PM_BLE_RADIO_START);
    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_STABLE) == PM_BLE_RADIO_KEEP);
}

static void root_recovery_stops_radio_then_stable_usb_restarts_it(void) {
    pm_ble_lifecycle_state_t state;
    pm_ble_lifecycle_init(&state);
    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_STABLE) == PM_BLE_RADIO_START);

    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_ROOT_RECOVERY) ==
           PM_BLE_RADIO_STOP);
    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_ROOT_RECOVERY) ==
           PM_BLE_RADIO_OFF);
    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_STABLE) == PM_BLE_RADIO_START);
}

static void endpoint_memory_failure_requests_usb_recovery(void) {
    pm_ble_lifecycle_state_t state;
    pm_ble_lifecycle_init(&state);
    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_STABLE) == PM_BLE_RADIO_START);

    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_ENDPOINT_MEMORY_FAILURE) ==
           PM_BLE_RADIO_STOP_AND_REQUEST_USB_RECOVERY);
    assert(pm_ble_lifecycle_poll(&state, PM_BLE_USB_ROOT_RECOVERY) ==
           PM_BLE_RADIO_OFF);
}

int main(void) {
    radio_starts_only_after_usb_is_stable();
    root_recovery_stops_radio_then_stable_usb_restarts_it();
    endpoint_memory_failure_requests_usb_recovery();
    return 0;
}
