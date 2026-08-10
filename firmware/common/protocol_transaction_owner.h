#ifndef PM_PROTOCOL_TRANSACTION_OWNER_H
#define PM_PROTOCOL_TRANSACTION_OWNER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PM_TRANSACTION_ROUTE_COUNT = 3u,
    PM_TRANSACTION_NO_OWNER = UINT8_MAX,
};

typedef struct {
    uint8_t owner_route;
} pm_transaction_owner_t;

#define PM_TRANSACTION_OWNER_INIT { PM_TRANSACTION_NO_OWNER }

bool pm_transaction_try_acquire(pm_transaction_owner_t *owner, uint8_t route);
bool pm_transaction_owned_by(const pm_transaction_owner_t *owner, uint8_t route);
bool pm_transaction_release_if_owner(pm_transaction_owner_t *owner, uint8_t route);
void pm_transaction_owner_reset(pm_transaction_owner_t *owner);

#ifdef __cplusplus
}
#endif

#endif
