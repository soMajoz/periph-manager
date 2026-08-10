#include "ble_command_metrics.h"

#include <limits.h>
#include <string.h>

static void increment(uint32_t *value)
{
    if (*value != UINT32_MAX) ++*value;
}

void pm_ble_command_metrics_init(pm_ble_command_metrics_t *metrics)
{
    if (metrics == NULL) return;
    memset(metrics, 0, sizeof(*metrics));
}

void pm_ble_command_metrics_observe_queue(pm_ble_command_metrics_t *metrics,
                                          size_t depth)
{
    if (metrics == NULL) return;
    const uint32_t bounded = depth > UINT32_MAX ? UINT32_MAX : (uint32_t)depth;
    if (bounded > metrics->queue_high_water) metrics->queue_high_water = bounded;
}

void pm_ble_command_metrics_record_completed(pm_ble_command_metrics_t *metrics,
                                             uint32_t latency_ms)
{
    if (metrics == NULL) return;
    increment(&metrics->command_count);
    metrics->latency_ms[metrics->latency_next] =
        latency_ms > UINT16_MAX ? UINT16_MAX : (uint16_t)latency_ms;
    metrics->latency_next = (uint16_t)(
        (metrics->latency_next + 1u) % PM_BLE_COMMAND_LATENCY_SAMPLES);
    if (metrics->latency_count < PM_BLE_COMMAND_LATENCY_SAMPLES) {
        ++metrics->latency_count;
    }
}

void pm_ble_command_metrics_record_rx_oversize(pm_ble_command_metrics_t *metrics)
{
    if (metrics != NULL) increment(&metrics->rx_oversize_count);
}

void pm_ble_command_metrics_record_reconnect(pm_ble_command_metrics_t *metrics)
{
    if (metrics != NULL) increment(&metrics->reconnect_count);
}

static uint32_t percentile(const pm_ble_command_metrics_t *metrics,
                           uint32_t percent)
{
    if (metrics == NULL || metrics->latency_count == 0u) return 0u;
    uint16_t sorted[PM_BLE_COMMAND_LATENCY_SAMPLES] = {0};
    const size_t count = metrics->latency_count;
    memcpy(sorted, metrics->latency_ms, count * sizeof(sorted[0]));
    for (size_t index = 1; index < count; ++index) {
        const uint16_t value = sorted[index];
        size_t insert = index;
        while (insert > 0u && sorted[insert - 1u] > value) {
            sorted[insert] = sorted[insert - 1u];
            --insert;
        }
        sorted[insert] = value;
    }
    const size_t rank = (count * percent + 99u) / 100u;
    return sorted[rank == 0u ? 0u : rank - 1u];
}

uint32_t pm_ble_command_metrics_p95_ms(const pm_ble_command_metrics_t *metrics)
{
    return percentile(metrics, 95u);
}

uint32_t pm_ble_command_metrics_p99_ms(const pm_ble_command_metrics_t *metrics)
{
    return percentile(metrics, 99u);
}
