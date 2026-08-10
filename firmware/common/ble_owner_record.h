#ifndef PM_BLE_OWNER_RECORD_H
#define PM_BLE_OWNER_RECORD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PM_BLE_OWNER_RECORD_VERSION = 1u,
    PM_BLE_OWNER_ADDRESS_SIZE = 6u,
};

typedef struct {
    uint8_t version;
    uint8_t address_type;
    uint8_t identity_address[PM_BLE_OWNER_ADDRESS_SIZE];
    uint32_t checksum;
} pm_ble_owner_record_t;

void pm_ble_owner_record_make(pm_ble_owner_record_t *record,
                              uint8_t address_type,
                              const uint8_t identity_address[PM_BLE_OWNER_ADDRESS_SIZE]);
bool pm_ble_owner_record_valid(const pm_ble_owner_record_t *record);
bool pm_ble_owner_record_matches(
    const pm_ble_owner_record_t *record,
    uint8_t address_type,
    const uint8_t identity_address[PM_BLE_OWNER_ADDRESS_SIZE]);

#ifdef __cplusplus
}
#endif

#endif
