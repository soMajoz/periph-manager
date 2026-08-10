#include "ble_owner_record.h"

#include <stddef.h>
#include <string.h>

static uint32_t crc32_iso_hdlc(const uint8_t *data, size_t size) {
    uint32_t crc = UINT32_MAX;
    size_t byte_index;

    for (byte_index = 0; byte_index < size; ++byte_index) {
        unsigned bit_index;
        crc ^= data[byte_index];
        for (bit_index = 0; bit_index < 8u; ++bit_index) {
            const uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1u) ^ (0xedb88320u & mask);
        }
    }
    return crc ^ UINT32_MAX;
}

static uint32_t record_checksum(const pm_ble_owner_record_t *record) {
    uint8_t identity[2u + PM_BLE_OWNER_ADDRESS_SIZE];
    identity[0] = record->version;
    identity[1] = record->address_type;
    memcpy(&identity[2], record->identity_address, PM_BLE_OWNER_ADDRESS_SIZE);
    return crc32_iso_hdlc(identity, sizeof identity);
}

void pm_ble_owner_record_make(pm_ble_owner_record_t *record,
                              uint8_t address_type,
                              const uint8_t identity_address[PM_BLE_OWNER_ADDRESS_SIZE]) {
    if (record == NULL || identity_address == NULL) {
        return;
    }

    record->version = PM_BLE_OWNER_RECORD_VERSION;
    record->address_type = address_type;
    memcpy(record->identity_address, identity_address, PM_BLE_OWNER_ADDRESS_SIZE);
    record->checksum = record_checksum(record);
}

bool pm_ble_owner_record_valid(const pm_ble_owner_record_t *record) {
    return record != NULL && record->version == PM_BLE_OWNER_RECORD_VERSION &&
           record->checksum == record_checksum(record);
}

bool pm_ble_owner_record_matches(
    const pm_ble_owner_record_t *record,
    uint8_t address_type,
    const uint8_t identity_address[PM_BLE_OWNER_ADDRESS_SIZE]) {
    return identity_address != NULL && pm_ble_owner_record_valid(record) &&
           record->address_type == address_type &&
           memcmp(record->identity_address, identity_address,
                  PM_BLE_OWNER_ADDRESS_SIZE) == 0;
}
