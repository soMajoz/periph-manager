#include "protocol_transaction_owner.h"

#include <stddef.h>

static bool route_valid(uint8_t route) {
    return route < PM_TRANSACTION_ROUTE_COUNT;
}

bool pm_transaction_try_acquire(pm_transaction_owner_t *owner, uint8_t route) {
    if (owner == NULL || !route_valid(route)) {
        return false;
    }
    if (owner->owner_route == PM_TRANSACTION_NO_OWNER) {
        owner->owner_route = route;
        return true;
    }
    return owner->owner_route == route;
}

bool pm_transaction_owned_by(const pm_transaction_owner_t *owner, uint8_t route) {
    return owner != NULL && route_valid(route) && owner->owner_route == route;
}

bool pm_transaction_release_if_owner(pm_transaction_owner_t *owner, uint8_t route) {
    if (!pm_transaction_owned_by(owner, route)) {
        return false;
    }
    owner->owner_route = PM_TRANSACTION_NO_OWNER;
    return true;
}

void pm_transaction_owner_reset(pm_transaction_owner_t *owner) {
    if (owner != NULL) {
        owner->owner_route = PM_TRANSACTION_NO_OWNER;
    }
}
