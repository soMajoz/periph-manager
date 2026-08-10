#include "ble_owner_record.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

static const uint8_t OWNER_ADDRESS[6] = {0x10u, 0x21u, 0x32u, 0x43u, 0x54u, 0x65u};

static void one_record_validates_and_matches(void) {
    pm_ble_owner_record_t record;
    pm_ble_owner_record_make(&record, 1u, OWNER_ADDRESS);

    assert(pm_ble_owner_record_valid(&record));
    assert(pm_ble_owner_record_matches(&record, 1u, OWNER_ADDRESS));
}

static void every_identity_field_is_covered_by_integrity_check(void) {
    pm_ble_owner_record_t original;
    pm_ble_owner_record_make(&original, 1u, OWNER_ADDRESS);

    for (size_t byte_index = 0; byte_index < 8u; ++byte_index) {
        pm_ble_owner_record_t mutated = original;
        uint8_t *bytes = (uint8_t *)&mutated;
        bytes[byte_index] ^= 0x01u;
        assert(!pm_ble_owner_record_valid(&mutated));
    }

    pm_ble_owner_record_t checksum_mutated = original;
    checksum_mutated.checksum ^= 0x00000001u;
    assert(!pm_ble_owner_record_valid(&checksum_mutated));
}

static void only_version_one_is_accepted(void) {
    pm_ble_owner_record_t record;
    pm_ble_owner_record_make(&record, 1u, OWNER_ADDRESS);
    record.version = 2u;
    assert(!pm_ble_owner_record_valid(&record));
}

static void matching_rejects_wrong_type_address_and_corrupt_records(void) {
    pm_ble_owner_record_t record;
    uint8_t other_address[6] = {0x10u, 0x21u, 0x32u, 0x43u, 0x54u, 0x66u};
    pm_ble_owner_record_make(&record, 1u, OWNER_ADDRESS);

    assert(!pm_ble_owner_record_matches(&record, 0u, OWNER_ADDRESS));
    assert(!pm_ble_owner_record_matches(&record, 1u, other_address));
    record.checksum ^= 0x80000000u;
    assert(!pm_ble_owner_record_matches(&record, 1u, OWNER_ADDRESS));
}

int main(void) {
    one_record_validates_and_matches();
    every_identity_field_is_covered_by_integrity_check();
    only_version_one_is_accepted();
    matching_rejects_wrong_type_address_and_corrupt_records();
    return 0;
}
