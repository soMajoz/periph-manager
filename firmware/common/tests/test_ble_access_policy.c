#include "ble_access_policy.h"

#include <assert.h>
#include <stdint.h>

static const pm_ble_peer_identity_t OWNER_ADDRESS = {
    1u, {0x10u, 0x21u, 0x32u, 0x43u, 0x54u, 0x65u},
};
static const pm_ble_peer_identity_t FOREIGN_ADDRESS = {
    1u, {0x10u, 0x21u, 0x32u, 0x43u, 0x54u, 0x66u},
};

static pm_ble_owner_record_t owner_record(void) {
    pm_ble_owner_record_t owner;
    pm_ble_owner_record_make(&owner, OWNER_ADDRESS.address_type,
                             OWNER_ADDRESS.identity_address);
    return owner;
}

static void security_boundaries_are_literal(void) {
    pm_ble_owner_record_t owner = owner_record();

    assert(pm_ble_access_check(&owner, &OWNER_ADDRESS, false, true, false) ==
           PM_BLE_ACCESS_REJECT_UNENCRYPTED);
    assert(pm_ble_access_check(&owner, &OWNER_ADDRESS, true, true, false) ==
           PM_BLE_ACCESS_ACCEPT_OWNER);
    assert(pm_ble_access_check(&owner, &FOREIGN_ADDRESS, true, true, false) ==
           PM_BLE_ACCESS_REJECT_FOREIGN);
    assert(pm_ble_access_check(NULL, &FOREIGN_ADDRESS, true, true, true) ==
           PM_BLE_ACCESS_ACCEPT_PAIRING_CANDIDATE);
}

static void bonding_and_physical_window_are_mandatory(void) {
    pm_ble_owner_record_t owner = owner_record();

    assert(pm_ble_access_check(&owner, &OWNER_ADDRESS, true, false, false) ==
           PM_BLE_ACCESS_REJECT_UNBONDED);
    assert(pm_ble_access_check(NULL, &FOREIGN_ADDRESS, true, false, true) ==
           PM_BLE_ACCESS_REJECT_UNBONDED);
    assert(pm_ble_access_check(NULL, &FOREIGN_ADDRESS, true, true, false) ==
           PM_BLE_ACCESS_REJECT_PAIRING_CLOSED);
}

static void corrupt_owner_record_never_grants_access(void) {
    pm_ble_owner_record_t owner = owner_record();
    owner.checksum ^= 1u;

    assert(pm_ble_access_check(&owner, &OWNER_ADDRESS, true, true, true) ==
           PM_BLE_ACCESS_REJECT_INVALID_OWNER);
}

int main(void) {
    security_boundaries_are_literal();
    bonding_and_physical_window_are_mandatory();
    corrupt_owner_record_never_grants_access();
    return 0;
}
