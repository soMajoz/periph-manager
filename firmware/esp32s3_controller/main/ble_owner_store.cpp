#include "ble_owner_store.hpp"

#include "nvs.h"

namespace {

constexpr char NVS_NAMESPACE[] = "pm1_ble";
constexpr char OWNER_KEY[] = "owner";

bool erase_invalid_owner(nvs_handle_t handle)
{
    const esp_err_t erased = nvs_erase_key(handle, OWNER_KEY);
    return (erased == ESP_OK || erased == ESP_ERR_NVS_NOT_FOUND) &&
           nvs_commit(handle) == ESP_OK;
}

}  // namespace

bool ble_owner_store_load(pm_ble_owner_record_t *record)
{
    if (record == nullptr) return false;
    nvs_handle_t handle = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;

    size_t size = sizeof(*record);
    const esp_err_t result = nvs_get_blob(handle, OWNER_KEY, record, &size);
    const bool valid = result == ESP_OK && size == sizeof(*record) &&
                       pm_ble_owner_record_valid(record);
    if (!valid && result != ESP_ERR_NVS_NOT_FOUND) {
        (void)erase_invalid_owner(handle);
    }
    nvs_close(handle);
    return valid;
}

bool ble_owner_store_save(const pm_ble_owner_record_t &record)
{
    if (!pm_ble_owner_record_valid(&record)) return false;
    nvs_handle_t handle = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool saved = nvs_set_blob(handle, OWNER_KEY, &record, sizeof(record)) == ESP_OK &&
                       nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return saved;
}

bool ble_owner_store_clear()
{
    nvs_handle_t handle = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool cleared = erase_invalid_owner(handle);
    nvs_close(handle);
    return cleared;
}
