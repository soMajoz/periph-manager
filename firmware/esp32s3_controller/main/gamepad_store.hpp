#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

extern "C" {
#include "pm_gamepad_mapping.h"
}

enum {
    GAMEPAD_STORE_SLOT_COUNT = 2,
    GAMEPAD_STORE_NO_SLOT = 0xff,
    GAMEPAD_STORE_RECORD_MAX_SIZE =
        16 + PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE,
};

using gamepad_store_read_record_fn = bool (*)(
    void *context, uint8_t slot, uint8_t *bytes, size_t capacity,
    size_t *length);
using gamepad_store_write_record_fn = bool (*)(
    void *context, uint8_t slot, const uint8_t *bytes, size_t length);
using gamepad_store_read_active_fn = bool (*)(void *context, uint8_t *slot);
using gamepad_store_write_active_fn = bool (*)(void *context, uint8_t slot);

struct gamepad_store_backend_t {
    void *context;
    gamepad_store_read_record_fn read_record;
    gamepad_store_write_record_fn write_record;
    gamepad_store_read_active_fn read_active;
    gamepad_store_write_active_fn write_active;
};

struct gamepad_store_mailbox_t {
    pm_gamepad_mapping_t snapshot;
    bool pending;
};

bool gamepad_store_record_encode(const pm_gamepad_mapping_t *mapping,
                                 uint8_t *bytes, size_t capacity,
                                 size_t *length);
bool gamepad_store_record_decode(const uint8_t *bytes, size_t length,
                                 pm_gamepad_mapping_t *mapping);
bool gamepad_store_load_with_backend(const gamepad_store_backend_t *backend,
                                     pm_gamepad_mapping_t *mapping,
                                     uint8_t *slot);
bool gamepad_store_commit_with_backend(const gamepad_store_backend_t *backend,
                                       const pm_gamepad_mapping_t *mapping,
                                       uint8_t *slot);
void gamepad_store_mailbox_init(gamepad_store_mailbox_t *mailbox);
void gamepad_store_mailbox_schedule(gamepad_store_mailbox_t *mailbox,
                                    const pm_gamepad_mapping_t *mapping);
bool gamepad_store_mailbox_take(gamepad_store_mailbox_t *mailbox,
                                pm_gamepad_mapping_t *mapping);

#ifdef ESP_PLATFORM
// The ESP adapter owns two NVS blobs and a one-deep coalescing mailbox. The
// handle is passed as an integer to keep this header usable by native tests.
bool gamepad_store_init(uint32_t nvs_handle,
                        pm_gamepad_mapping_t *mapping);
void gamepad_store_schedule(const pm_gamepad_mapping_t *mapping);
bool gamepad_store_flush();
// Archive restore stages the inactive record and active marker without
// committing. The caller commits archive metadata and this marker together.
bool gamepad_store_stage(const pm_gamepad_mapping_t *mapping, uint8_t *slot,
                         uint8_t *previous_slot);
void gamepad_store_rollback_stage(uint8_t previous_slot);
#endif
