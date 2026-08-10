#pragma once

#include "ble_owner_record.h"

bool ble_owner_store_load(pm_ble_owner_record_t *record);
bool ble_owner_store_save(const pm_ble_owner_record_t &record);
bool ble_owner_store_clear();
