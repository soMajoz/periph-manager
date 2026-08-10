#include "ble_start_diagnostics.h"

#include <assert.h>
#include <stdint.h>

static void records_the_latest_failed_stage_without_losing_history(void) {
    pm_ble_start_diagnostics_t diagnostics = PM_BLE_START_DIAGNOSTICS_INIT;

    pm_ble_start_diagnostics_record(&diagnostics, 6u, 3);
    pm_ble_start_diagnostics_record(&diagnostics, 8u, 11);

    assert(diagnostics.failure_count == 2u);
    assert(diagnostics.last_error_stage == 8u);
    assert(diagnostics.last_error_code == 11);
}

static void success_clears_only_the_last_error(void) {
    pm_ble_start_diagnostics_t diagnostics = PM_BLE_START_DIAGNOSTICS_INIT;

    pm_ble_start_diagnostics_record(&diagnostics, 7u, -4);
    pm_ble_start_diagnostics_success(&diagnostics);

    assert(diagnostics.failure_count == 1u);
    assert(diagnostics.last_error_stage == 0u);
    assert(diagnostics.last_error_code == 0);
}

static void failure_counter_saturates(void) {
    pm_ble_start_diagnostics_t diagnostics = {
        UINT32_MAX, 0u, 0,
    };

    pm_ble_start_diagnostics_record(&diagnostics, 6u, 1);

    assert(diagnostics.failure_count == UINT32_MAX);
}

int main(void) {
    records_the_latest_failed_stage_without_losing_history();
    success_clears_only_the_last_error();
    failure_counter_saturates();
    return 0;
}
