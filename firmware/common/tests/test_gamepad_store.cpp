#include "gamepad_store.hpp"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace {

struct MemoryStore {
    uint8_t records[2][GAMEPAD_STORE_RECORD_MAX_SIZE] = {};
    size_t lengths[2] = {};
    uint8_t active = 0;
    bool active_valid = false;
    bool tear_next_write = false;
    bool reject_active_flip = false;
};

bool read_record(void *context, uint8_t slot, uint8_t *bytes,
                 size_t capacity, size_t *length)
{
    MemoryStore *store = static_cast<MemoryStore *>(context);
    if (slot > 1 || store->lengths[slot] == 0 ||
        store->lengths[slot] > capacity) {
        return false;
    }
    memcpy(bytes, store->records[slot], store->lengths[slot]);
    *length = store->lengths[slot];
    return true;
}

bool write_record(void *context, uint8_t slot, const uint8_t *bytes,
                  size_t length)
{
    MemoryStore *store = static_cast<MemoryStore *>(context);
    if (slot > 1 || length > GAMEPAD_STORE_RECORD_MAX_SIZE) return false;
    const size_t written = store->tear_next_write ? length / 2 : length;
    memcpy(store->records[slot], bytes, written);
    store->lengths[slot] = written;
    store->tear_next_write = false;
    return true;
}

bool read_active(void *context, uint8_t *slot)
{
    MemoryStore *store = static_cast<MemoryStore *>(context);
    if (!store->active_valid) return false;
    *slot = store->active;
    return true;
}

bool write_active(void *context, uint8_t slot)
{
    MemoryStore *store = static_cast<MemoryStore *>(context);
    if (store->reject_active_flip) return false;
    store->active = slot;
    store->active_valid = true;
    return true;
}

gamepad_store_backend_t backend(MemoryStore *store)
{
    return {store, read_record, write_record, read_active, write_active};
}

void transactional_ab_store_recovers_previous_record_after_torn_write()
{
    MemoryStore memory = {};
    gamepad_store_backend_t io = backend(&memory);
    pm_gamepad_mapping_t first = {};
    pm_gamepad_mapping_defaults(&first);
    uint8_t slot = 0xff;
    assert(gamepad_store_commit_with_backend(&io, &first, &slot));
    assert(slot <= 1);
    const uint8_t first_slot = slot;

    pm_gamepad_mapping_t second = first;
    pm_gamepad_validation_t validation = {};
    assert(pm_gamepad_mapping_mutate(
        &first, first.revision, PM_GAMEPAD_MAPPING_ADD,
        PM_GAMEPAD_TARGET_GUIDE, PM_GAMEPAD_SOURCE_KEY_ENTER,
        &second, &validation));
    memory.tear_next_write = true;
    assert(!gamepad_store_commit_with_backend(&io, &second, &slot));
    assert(memory.active == first_slot);

    pm_gamepad_mapping_t loaded = {};
    assert(gamepad_store_load_with_backend(&io, &loaded, &slot));
    assert(slot == first_slot);
    assert(loaded.revision == first.revision);
}

void active_flip_is_atomic_and_invalid_records_fall_back_to_defaults()
{
    MemoryStore memory = {};
    gamepad_store_backend_t io = backend(&memory);
    pm_gamepad_mapping_t defaults = {};
    pm_gamepad_mapping_defaults(&defaults);
    uint8_t slot = 0xff;

    assert(gamepad_store_load_with_backend(&io, &defaults, &slot));
    assert(slot == GAMEPAD_STORE_NO_SLOT);
    assert(defaults.count == 22);

    assert(gamepad_store_commit_with_backend(&io, &defaults, &slot));
    const uint8_t old_slot = slot;
    pm_gamepad_mapping_t changed = {};
    pm_gamepad_validation_t validation = {};
    assert(pm_gamepad_mapping_mutate(
        &defaults, defaults.revision, PM_GAMEPAD_MAPPING_CLEAR_TARGET,
        PM_GAMEPAD_TARGET_A, 0, &changed, &validation));
    memory.reject_active_flip = true;
    assert(!gamepad_store_commit_with_backend(&io, &changed, &slot));
    assert(memory.active == old_slot);

    pm_gamepad_mapping_t loaded = {};
    assert(gamepad_store_load_with_backend(&io, &loaded, &slot));
    assert(loaded.revision == defaults.revision);

    memory.records[old_slot][0] ^= 0x55;
    memory.lengths[1 - old_slot] = 3;
    memory.active_valid = false;
    assert(gamepad_store_load_with_backend(&io, &loaded, &slot));
    assert(slot == GAMEPAD_STORE_NO_SLOT);
    assert(loaded.revision == 1);
    assert(loaded.count == 22);
}

void mailbox_coalesces_and_record_crc_rejects_corruption()
{
    pm_gamepad_mapping_t first = {};
    pm_gamepad_mapping_defaults(&first);
    pm_gamepad_mapping_t second = first;
    second.revision = 2;
    gamepad_store_mailbox_t mailbox = {};
    gamepad_store_mailbox_init(&mailbox);
    gamepad_store_mailbox_schedule(&mailbox, &first);
    gamepad_store_mailbox_schedule(&mailbox, &second);
    pm_gamepad_mapping_t taken = {};
    assert(gamepad_store_mailbox_take(&mailbox, &taken));
    assert(taken.revision == 2);
    assert(!gamepad_store_mailbox_take(&mailbox, &taken));

    uint8_t bytes[GAMEPAD_STORE_RECORD_MAX_SIZE] = {};
    size_t length = 0;
    assert(gamepad_store_record_encode(&first, bytes, sizeof(bytes), &length));
    bytes[length - 1] ^= 0x01;
    assert(!gamepad_store_record_decode(bytes, length, &taken));
}

void fallback_record_survives_a_second_torn_write()
{
    MemoryStore memory = {};
    gamepad_store_backend_t io = backend(&memory);
    pm_gamepad_mapping_t first = {};
    pm_gamepad_mapping_defaults(&first);
    uint8_t active = GAMEPAD_STORE_NO_SLOT;
    assert(gamepad_store_commit_with_backend(&io, &first, &active));

    pm_gamepad_mapping_t fallback = first;
    fallback.revision = 2;
    const uint8_t fallback_slot = static_cast<uint8_t>(1U - active);
    uint8_t record[GAMEPAD_STORE_RECORD_MAX_SIZE] = {};
    size_t length = 0;
    assert(gamepad_store_record_encode(
        &fallback, record, sizeof(record), &length));
    assert(write_record(&memory, fallback_slot, record, length));
    memory.records[active][0] ^= 0x80;

    pm_gamepad_mapping_t loaded = {};
    uint8_t loaded_slot = GAMEPAD_STORE_NO_SLOT;
    assert(gamepad_store_load_with_backend(&io, &loaded, &loaded_slot));
    assert(loaded_slot == fallback_slot);
    assert(loaded.revision == 2);

    pm_gamepad_mapping_t next = fallback;
    next.revision = 3;
    memory.tear_next_write = true;
    assert(!gamepad_store_commit_with_backend(&io, &next, &loaded_slot));
    assert(gamepad_store_load_with_backend(&io, &loaded, &loaded_slot));
    assert(loaded_slot == fallback_slot);
    assert(loaded.revision == 2);
}

} // namespace

int main()
{
    transactional_ab_store_recovers_previous_record_after_torn_write();
    active_flip_is_atomic_and_invalid_records_fall_back_to_defaults();
    mailbox_coalesces_and_record_crc_rejects_corruption();
    fallback_record_survives_a_second_torn_write();
    return 0;
}
