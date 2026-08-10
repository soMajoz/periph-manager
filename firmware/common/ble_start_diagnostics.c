#include "ble_start_diagnostics.h"

#include <stddef.h>
#include <stdint.h>

void pm_ble_start_diagnostics_record(pm_ble_start_diagnostics_t *diagnostics,
                                     uint32_t stage,
                                     int32_t error_code) {
    if (diagnostics == NULL) {
        return;
    }
    if (diagnostics->failure_count != UINT32_MAX) {
        ++diagnostics->failure_count;
    }
    diagnostics->last_error_stage = stage;
    diagnostics->last_error_code = error_code;
}

void pm_ble_start_diagnostics_success(pm_ble_start_diagnostics_t *diagnostics) {
    if (diagnostics == NULL) {
        return;
    }
    diagnostics->last_error_stage = 0u;
    diagnostics->last_error_code = 0;
}
