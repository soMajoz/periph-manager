#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PM_BLE_COMMAND_LATENCY_SAMPLES 100u

typedef struct {
    uint16_t latency_ms[PM_BLE_COMMAND_LATENCY_SAMPLES];
    uint16_t latency_count;
    uint16_t latency_next;
    uint32_t command_count;
    uint32_t queue_high_water;
    uint32_t rx_oversize_count;
    uint32_t reconnect_count;
} pm_ble_command_metrics_t;

void pm_ble_command_metrics_init(pm_ble_command_metrics_t *metrics);
void pm_ble_command_metrics_observe_queue(pm_ble_command_metrics_t *metrics,
                                          size_t depth);
void pm_ble_command_metrics_record_completed(pm_ble_command_metrics_t *metrics,
                                             uint32_t latency_ms);
void pm_ble_command_metrics_record_rx_oversize(pm_ble_command_metrics_t *metrics);
void pm_ble_command_metrics_record_reconnect(pm_ble_command_metrics_t *metrics);
uint32_t pm_ble_command_metrics_p95_ms(const pm_ble_command_metrics_t *metrics);
uint32_t pm_ble_command_metrics_p99_ms(const pm_ble_command_metrics_t *metrics);

#ifdef __cplusplus
}
#endif
