#ifndef PM_BLE_START_DIAGNOSTICS_H
#define PM_BLE_START_DIAGNOSTICS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t failure_count;
    uint32_t last_error_stage;
    int32_t last_error_code;
} pm_ble_start_diagnostics_t;

#define PM_BLE_START_DIAGNOSTICS_INIT {0u, 0u, 0}

void pm_ble_start_diagnostics_record(pm_ble_start_diagnostics_t *diagnostics,
                                     uint32_t stage,
                                     int32_t error_code);
void pm_ble_start_diagnostics_success(pm_ble_start_diagnostics_t *diagnostics);

#ifdef __cplusplus
}
#endif

#endif
