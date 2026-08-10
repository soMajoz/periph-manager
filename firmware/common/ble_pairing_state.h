#ifndef PM_BLE_PAIRING_STATE_H
#define PM_BLE_PAIRING_STATE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PM_BLE_PAIRING_NONE = 0,
    PM_BLE_PAIRING_OPEN_WINDOW = 1,
    PM_BLE_PAIRING_RESET_OWNER_AND_OPEN = 2,
} pm_ble_pairing_action_t;

typedef struct {
    uint32_t pressed_since_ms;
    uint32_t window_deadline_ms;
    bool tracking_press;
    bool short_action_fired;
    bool reset_action_fired;
    bool window_active;
} pm_ble_pairing_state_t;

void pm_ble_pairing_init(pm_ble_pairing_state_t *state,
                         bool owner_present,
                         uint32_t now_ms);
pm_ble_pairing_action_t pm_ble_pairing_poll(pm_ble_pairing_state_t *state,
                                            bool button_pressed,
                                            bool owner_present,
                                            uint32_t now_ms);
void pm_ble_pairing_open_window(pm_ble_pairing_state_t *state,
                                uint32_t now_ms);
bool pm_ble_pairing_window_open(const pm_ble_pairing_state_t *state,
                                uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif
