#include "gamepad_store.hpp"

#include <string.h>

namespace {

constexpr uint32_t RECORD_MAGIC = UINT32_C(0x314d5047); // GPM1
constexpr uint8_t RECORD_SCHEMA = 1;
constexpr size_t RECORD_HEADER_SIZE = 16;

void write_u16(uint8_t *bytes, uint16_t value)
{
    bytes[0] = static_cast<uint8_t>(value);
    bytes[1] = static_cast<uint8_t>(value >> 8);
}

void write_u32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = static_cast<uint8_t>(value);
    bytes[1] = static_cast<uint8_t>(value >> 8);
    bytes[2] = static_cast<uint8_t>(value >> 16);
    bytes[3] = static_cast<uint8_t>(value >> 24);
}

uint16_t read_u16(const uint8_t *bytes)
{
    return static_cast<uint16_t>(bytes[0]) |
           static_cast<uint16_t>(static_cast<uint16_t>(bytes[1]) << 8);
}

uint32_t read_u32(const uint8_t *bytes)
{
    return static_cast<uint32_t>(bytes[0]) |
           (static_cast<uint32_t>(bytes[1]) << 8) |
           (static_cast<uint32_t>(bytes[2]) << 16) |
           (static_cast<uint32_t>(bytes[3]) << 24);
}

uint32_t crc32(const uint8_t *bytes, size_t length)
{
    uint32_t crc = UINT32_MAX;
    for (size_t index = 0; index < length; ++index) {
        crc ^= bytes[index];
        for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^
                  (UINT32_C(0xedb88320) &
                   static_cast<uint32_t>(-static_cast<int32_t>(crc & 1U)));
        }
    }
    return ~crc;
}

bool backend_valid(const gamepad_store_backend_t *backend)
{
    return backend != nullptr && backend->read_record != nullptr &&
           backend->write_record != nullptr && backend->read_active != nullptr &&
           backend->write_active != nullptr;
}

bool read_valid_slot(const gamepad_store_backend_t *backend, uint8_t slot,
                     pm_gamepad_mapping_t *mapping)
{
    uint8_t record[GAMEPAD_STORE_RECORD_MAX_SIZE] = {};
    size_t length = 0;
    return backend->read_record(backend->context, slot, record,
                                sizeof(record), &length) &&
           gamepad_store_record_decode(record, length, mapping);
}

} // namespace

bool gamepad_store_record_encode(const pm_gamepad_mapping_t *mapping,
                                 uint8_t *bytes, size_t capacity,
                                 size_t *length)
{
    if (mapping == nullptr || bytes == nullptr || length == nullptr ||
        capacity < RECORD_HEADER_SIZE) {
        return false;
    }
    pm_gamepad_validation_t validation = {};
    if (!pm_gamepad_mapping_validate(mapping, &validation)) return false;
    const size_t payload_length = pm_gamepad_mapping_encode(
        mapping, bytes + RECORD_HEADER_SIZE, capacity - RECORD_HEADER_SIZE);
    if (payload_length == 0 ||
        payload_length > PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE) {
        return false;
    }
    write_u32(bytes, RECORD_MAGIC);
    bytes[4] = RECORD_SCHEMA;
    bytes[5] = 0;
    write_u16(bytes + 6, static_cast<uint16_t>(payload_length));
    write_u32(bytes + 8, mapping->revision);
    write_u32(bytes + 12, crc32(bytes + RECORD_HEADER_SIZE,
                                payload_length));
    *length = RECORD_HEADER_SIZE + payload_length;
    return true;
}

bool gamepad_store_record_decode(const uint8_t *bytes, size_t length,
                                 pm_gamepad_mapping_t *mapping)
{
    if (bytes == nullptr || mapping == nullptr ||
        length < RECORD_HEADER_SIZE || read_u32(bytes) != RECORD_MAGIC ||
        bytes[4] != RECORD_SCHEMA || bytes[5] != 0) {
        return false;
    }
    const size_t payload_length = read_u16(bytes + 6);
    if (payload_length == 0 ||
        payload_length > PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE ||
        length != RECORD_HEADER_SIZE + payload_length ||
        read_u32(bytes + 12) !=
            crc32(bytes + RECORD_HEADER_SIZE, payload_length) ||
        !pm_gamepad_mapping_decode(bytes + RECORD_HEADER_SIZE,
                                   payload_length, mapping) ||
        mapping->revision != read_u32(bytes + 8)) {
        return false;
    }
    return true;
}

bool gamepad_store_load_with_backend(const gamepad_store_backend_t *backend,
                                     pm_gamepad_mapping_t *mapping,
                                     uint8_t *slot)
{
    if (!backend_valid(backend) || mapping == nullptr || slot == nullptr) {
        return false;
    }
    pm_gamepad_mapping_t records[GAMEPAD_STORE_SLOT_COUNT] = {};
    bool valid[GAMEPAD_STORE_SLOT_COUNT] = {};
    for (uint8_t index = 0; index < GAMEPAD_STORE_SLOT_COUNT; ++index) {
        valid[index] = read_valid_slot(backend, index, &records[index]);
    }
    uint8_t active = GAMEPAD_STORE_NO_SLOT;
    if (backend->read_active(backend->context, &active) &&
        active < GAMEPAD_STORE_SLOT_COUNT && valid[active]) {
        *mapping = records[active];
        *slot = active;
        return true;
    }
    if (valid[0] || valid[1]) {
        const uint8_t selected = !valid[0] ? 1 :
            (!valid[1] || records[0].revision >= records[1].revision ? 0 : 1);
        *mapping = records[selected];
        *slot = selected;
        return true;
    }
    pm_gamepad_mapping_defaults(mapping);
    *slot = GAMEPAD_STORE_NO_SLOT;
    return true;
}

bool gamepad_store_commit_with_backend(const gamepad_store_backend_t *backend,
                                       const pm_gamepad_mapping_t *mapping,
                                       uint8_t *slot)
{
    if (!backend_valid(backend) || mapping == nullptr || slot == nullptr) {
        return false;
    }
    pm_gamepad_mapping_t current = {};
    uint8_t selected = GAMEPAD_STORE_NO_SLOT;
    if (!gamepad_store_load_with_backend(backend, &current, &selected)) {
        return false;
    }
    const uint8_t inactive = selected < GAMEPAD_STORE_SLOT_COUNT
        ? static_cast<uint8_t>(1U - selected) : 0;
    uint8_t record[GAMEPAD_STORE_RECORD_MAX_SIZE] = {};
    size_t length = 0;
    if (!gamepad_store_record_encode(mapping, record, sizeof(record), &length) ||
        !backend->write_record(backend->context, inactive, record, length)) {
        return false;
    }
    pm_gamepad_mapping_t verified = {};
    if (!read_valid_slot(backend, inactive, &verified) ||
        verified.revision != mapping->revision ||
        !backend->write_active(backend->context, inactive)) {
        return false;
    }
    *slot = inactive;
    return true;
}

void gamepad_store_mailbox_init(gamepad_store_mailbox_t *mailbox)
{
    if (mailbox != nullptr) memset(mailbox, 0, sizeof(*mailbox));
}

void gamepad_store_mailbox_schedule(gamepad_store_mailbox_t *mailbox,
                                    const pm_gamepad_mapping_t *mapping)
{
    if (mailbox == nullptr || mapping == nullptr) return;
    mailbox->snapshot = *mapping;
    mailbox->pending = true;
}

bool gamepad_store_mailbox_take(gamepad_store_mailbox_t *mailbox,
                                pm_gamepad_mapping_t *mapping)
{
    if (mailbox == nullptr || mapping == nullptr || !mailbox->pending) {
        return false;
    }
    *mapping = mailbox->snapshot;
    mailbox->pending = false;
    return true;
}

#ifdef ESP_PLATFORM

extern "C" {
#include "freertos/FreeRTOS.h"
#include "nvs.h"
}

namespace {

constexpr const char *RECORD_KEYS[GAMEPAD_STORE_SLOT_COUNT] = {
    "gp_map_a", "gp_map_b"};
constexpr const char *ACTIVE_KEY = "gp_map_active";
nvs_handle_t store_handle = 0;
gamepad_store_mailbox_t store_mailbox = {};
uint32_t store_mailbox_deadline_ticks = 0;
portMUX_TYPE store_mux = portMUX_INITIALIZER_UNLOCKED;

bool nvs_read_record(void *, uint8_t slot, uint8_t *bytes,
                     size_t capacity, size_t *length)
{
    if (slot >= GAMEPAD_STORE_SLOT_COUNT || length == nullptr) return false;
    size_t stored = 0;
    if (nvs_get_blob(store_handle, RECORD_KEYS[slot], nullptr, &stored) != ESP_OK ||
        stored == 0 || stored > capacity ||
        nvs_get_blob(store_handle, RECORD_KEYS[slot], bytes, &stored) != ESP_OK) {
        return false;
    }
    *length = stored;
    return true;
}

bool nvs_write_record(void *, uint8_t slot, const uint8_t *bytes,
                      size_t length)
{
    return slot < GAMEPAD_STORE_SLOT_COUNT &&
           nvs_set_blob(store_handle, RECORD_KEYS[slot], bytes, length) == ESP_OK;
}

bool nvs_read_active(void *, uint8_t *slot)
{
    return slot != nullptr &&
           nvs_get_u8(store_handle, ACTIVE_KEY, slot) == ESP_OK &&
           *slot < GAMEPAD_STORE_SLOT_COUNT;
}

bool nvs_write_active(void *, uint8_t slot)
{
    return slot < GAMEPAD_STORE_SLOT_COUNT &&
           nvs_set_u8(store_handle, ACTIVE_KEY, slot) == ESP_OK &&
           nvs_commit(store_handle) == ESP_OK;
}

gamepad_store_backend_t nvs_backend()
{
    return {nullptr, nvs_read_record, nvs_write_record,
            nvs_read_active, nvs_write_active};
}

} // namespace

bool gamepad_store_init(uint32_t nvs_handle,
                        pm_gamepad_mapping_t *mapping)
{
    store_handle = static_cast<nvs_handle_t>(nvs_handle);
    gamepad_store_mailbox_init(&store_mailbox);
    uint8_t slot = GAMEPAD_STORE_NO_SLOT;
    const gamepad_store_backend_t backend = nvs_backend();
    if (store_handle == 0 ||
        !gamepad_store_load_with_backend(&backend, mapping, &slot)) {
        return false;
    }
    if (pm_gamepad_mapping_upgrade_legacy_defaults(mapping)) {
        /* Persist lazily; boot and physical HID forwarding never wait on NVS. */
        gamepad_store_mailbox_schedule(&store_mailbox, mapping);
    }
    return true;
}

void gamepad_store_schedule(const pm_gamepad_mapping_t *mapping)
{
    if (mapping == nullptr) return;
    portENTER_CRITICAL(&store_mux);
    gamepad_store_mailbox_schedule(&store_mailbox, mapping);
    store_mailbox_deadline_ticks = xTaskGetTickCount() + pdMS_TO_TICKS(1500);
    portEXIT_CRITICAL(&store_mux);
}

bool gamepad_store_flush()
{
    pm_gamepad_mapping_t pending = {};
    portENTER_CRITICAL(&store_mux);
    if (store_mailbox.pending && static_cast<int32_t>(xTaskGetTickCount() - store_mailbox_deadline_ticks) < 0) {
        portEXIT_CRITICAL(&store_mux);
        return true;
    }
    const bool available = gamepad_store_mailbox_take(&store_mailbox, &pending);
    portEXIT_CRITICAL(&store_mux);
    if (!available) return true;
    uint8_t slot = GAMEPAD_STORE_NO_SLOT;
    const gamepad_store_backend_t backend = nvs_backend();
    if (gamepad_store_commit_with_backend(&backend, &pending, &slot)) return true;
    portENTER_CRITICAL(&store_mux);
    if (!store_mailbox.pending) {
        gamepad_store_mailbox_schedule(&store_mailbox, &pending);
    }
    portEXIT_CRITICAL(&store_mux);
    return false;
}

bool gamepad_store_stage(const pm_gamepad_mapping_t *mapping, uint8_t *slot,
                         uint8_t *previous_slot)
{
    if (mapping == nullptr || slot == nullptr || previous_slot == nullptr ||
        store_handle == 0) return false;
    const gamepad_store_backend_t backend = nvs_backend();
    pm_gamepad_mapping_t current = {};
    uint8_t selected = GAMEPAD_STORE_NO_SLOT;
    if (!gamepad_store_load_with_backend(&backend, &current, &selected)) {
        return false;
    }
    const uint8_t inactive = selected < GAMEPAD_STORE_SLOT_COUNT
        ? static_cast<uint8_t>(1U - selected) : 0;
    uint8_t record[GAMEPAD_STORE_RECORD_MAX_SIZE] = {};
    size_t length = 0;
    pm_gamepad_mapping_t verified = {};
    if (!gamepad_store_record_encode(mapping, record, sizeof(record), &length) ||
        !gamepad_store_record_decode(record, length, &verified) ||
        !nvs_write_record(nullptr, inactive, record, length) ||
        nvs_set_u8(store_handle, ACTIVE_KEY, inactive) != ESP_OK) {
        return false;
    }
    *previous_slot = selected;
    *slot = inactive;
    return true;
}

void gamepad_store_rollback_stage(uint8_t previous_slot)
{
    if (store_handle == 0) return;
    if (previous_slot < GAMEPAD_STORE_SLOT_COUNT) {
        (void)nvs_set_u8(store_handle, ACTIVE_KEY, previous_slot);
    } else {
        (void)nvs_erase_key(store_handle, ACTIVE_KEY);
    }
}

#endif
