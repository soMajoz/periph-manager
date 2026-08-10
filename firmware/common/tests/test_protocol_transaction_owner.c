#include "protocol_transaction_owner.h"

#include <assert.h>
#include <stdint.h>

static void ble_route_owns_until_commit_or_disconnect(void) {
    pm_transaction_owner_t owner = PM_TRANSACTION_OWNER_INIT;
    const uint8_t ble_route = 2u;
    const uint8_t pc_route = 1u;

    assert(pm_transaction_try_acquire(&owner, ble_route));
    assert(pm_transaction_try_acquire(&owner, ble_route));
    assert(pm_transaction_owned_by(&owner, ble_route));
    assert(!pm_transaction_try_acquire(&owner, pc_route));
    assert(!pm_transaction_release_if_owner(&owner, pc_route));
    assert(pm_transaction_release_if_owner(&owner, ble_route));
    assert(pm_transaction_try_acquire(&owner, pc_route));
    assert(pm_transaction_release_if_owner(&owner, pc_route));
    assert(pm_transaction_try_acquire(&owner, ble_route));
}

static void reacquiring_from_the_same_route_is_idempotent(void) {
    pm_transaction_owner_t owner = PM_TRANSACTION_OWNER_INIT;

    assert(pm_transaction_try_acquire(&owner, 0u));
    assert(pm_transaction_try_acquire(&owner, 0u));
    assert(pm_transaction_owned_by(&owner, 0u));
}

static void archive_and_firmware_have_independent_owners(void) {
    pm_transaction_owner_t archive_owner = PM_TRANSACTION_OWNER_INIT;
    pm_transaction_owner_t firmware_owner = PM_TRANSACTION_OWNER_INIT;

    assert(pm_transaction_try_acquire(&archive_owner, 0u));
    assert(pm_transaction_try_acquire(&firmware_owner, 2u));
    assert(pm_transaction_owned_by(&archive_owner, 0u));
    assert(pm_transaction_owned_by(&firmware_owner, 2u));
    assert(!pm_transaction_owned_by(&archive_owner, 2u));
    assert(!pm_transaction_owned_by(&firmware_owner, 0u));
}

static void invalid_routes_never_acquire_match_or_release(void) {
    pm_transaction_owner_t owner = PM_TRANSACTION_OWNER_INIT;

    assert(!pm_transaction_try_acquire(&owner, PM_TRANSACTION_ROUTE_COUNT));
    assert(!pm_transaction_try_acquire(&owner, UINT8_MAX));
    assert(!pm_transaction_owned_by(&owner, PM_TRANSACTION_ROUTE_COUNT));
    assert(!pm_transaction_release_if_owner(&owner, UINT8_MAX));
    assert(pm_transaction_try_acquire(&owner, 1u));
}

static void reset_releases_an_owner_without_knowing_its_route(void) {
    pm_transaction_owner_t owner = PM_TRANSACTION_OWNER_INIT;
    assert(pm_transaction_try_acquire(&owner, 2u));

    pm_transaction_owner_reset(&owner);

    assert(!pm_transaction_owned_by(&owner, 2u));
    assert(pm_transaction_try_acquire(&owner, 0u));
}

int main(void) {
    ble_route_owns_until_commit_or_disconnect();
    reacquiring_from_the_same_route_is_idempotent();
    archive_and_firmware_have_independent_owners();
    invalid_routes_never_acquire_match_or_release();
    reset_releases_an_owner_without_knowing_its_route();
    return 0;
}
