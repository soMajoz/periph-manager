#include "ble_access_policy.h"

#include <stddef.h>

pm_ble_access_decision_t pm_ble_access_check(
    const pm_ble_owner_record_t *owner,
    const pm_ble_peer_identity_t *peer,
    bool encrypted,
    bool bonded,
    bool pairing_window_open) {
    if (peer == NULL) {
        return PM_BLE_ACCESS_REJECT_FOREIGN;
    }
    if (owner != NULL && !pm_ble_owner_record_valid(owner)) {
        return PM_BLE_ACCESS_REJECT_INVALID_OWNER;
    }
    if (!encrypted) {
        return PM_BLE_ACCESS_REJECT_UNENCRYPTED;
    }
    if (!bonded) {
        return PM_BLE_ACCESS_REJECT_UNBONDED;
    }

    if (owner != NULL) {
        return pm_ble_owner_record_matches(owner, peer->address_type,
                                           peer->identity_address)
                   ? PM_BLE_ACCESS_ACCEPT_OWNER
                   : PM_BLE_ACCESS_REJECT_FOREIGN;
    }
    return pairing_window_open ? PM_BLE_ACCESS_ACCEPT_PAIRING_CANDIDATE
                               : PM_BLE_ACCESS_REJECT_PAIRING_CLOSED;
}
