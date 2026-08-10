#ifndef PM_BLE_ACCESS_POLICY_H
#define PM_BLE_ACCESS_POLICY_H

#include "ble_owner_record.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t address_type;
    uint8_t identity_address[PM_BLE_OWNER_ADDRESS_SIZE];
} pm_ble_peer_identity_t;

typedef enum {
    PM_BLE_ACCESS_ACCEPT_OWNER = 0,
    PM_BLE_ACCESS_ACCEPT_PAIRING_CANDIDATE = 1,
    PM_BLE_ACCESS_REJECT_UNENCRYPTED = 2,
    PM_BLE_ACCESS_REJECT_UNBONDED = 3,
    PM_BLE_ACCESS_REJECT_FOREIGN = 4,
    PM_BLE_ACCESS_REJECT_PAIRING_CLOSED = 5,
    PM_BLE_ACCESS_REJECT_INVALID_OWNER = 6,
} pm_ble_access_decision_t;

pm_ble_access_decision_t pm_ble_access_check(
    const pm_ble_owner_record_t *owner,
    const pm_ble_peer_identity_t *peer,
    bool encrypted,
    bool bonded,
    bool pairing_window_open);

#ifdef __cplusplus
}
#endif

#endif
