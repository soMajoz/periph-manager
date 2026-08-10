#include "ble_command_metrics.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static void records_bounded_percentiles_and_counters(void)
{
    pm_ble_command_metrics_t metrics;
    pm_ble_command_metrics_init(&metrics);

    pm_ble_command_metrics_observe_queue(&metrics, 1u);
    pm_ble_command_metrics_observe_queue(&metrics, 4u);
    pm_ble_command_metrics_observe_queue(&metrics, 2u);
    pm_ble_command_metrics_record_rx_oversize(&metrics);
    pm_ble_command_metrics_record_rx_oversize(&metrics);
    pm_ble_command_metrics_record_reconnect(&metrics);

    for (uint32_t latency = 1u; latency <= 100u; ++latency) {
        pm_ble_command_metrics_record_completed(&metrics, latency);
    }

    assert(metrics.command_count == 100u);
    assert(metrics.queue_high_water == 4u);
    assert(metrics.rx_oversize_count == 2u);
    assert(metrics.reconnect_count == 1u);
    assert(pm_ble_command_metrics_p95_ms(&metrics) == 95u);
    assert(pm_ble_command_metrics_p99_ms(&metrics) == 99u);

    pm_ble_command_metrics_record_completed(&metrics, 101u);
    assert(metrics.command_count == 101u);
    assert(pm_ble_command_metrics_p95_ms(&metrics) == 96u);
    assert(pm_ble_command_metrics_p99_ms(&metrics) == 100u);
}

static void empty_metrics_report_zero_and_latency_is_saturated(void)
{
    pm_ble_command_metrics_t metrics;
    pm_ble_command_metrics_init(&metrics);

    assert(pm_ble_command_metrics_p95_ms(&metrics) == 0u);
    assert(pm_ble_command_metrics_p99_ms(&metrics) == 0u);
    pm_ble_command_metrics_record_completed(&metrics, UINT32_MAX);
    assert(pm_ble_command_metrics_p95_ms(&metrics) == UINT16_MAX);
    assert(pm_ble_command_metrics_p99_ms(&metrics) == UINT16_MAX);
}

int main(void)
{
    records_bounded_percentiles_and_counters();
    empty_metrics_report_zero_and_latency_is_saturated();
    puts("ble command metrics tests passed");
    return 0;
}
