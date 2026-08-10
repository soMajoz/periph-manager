#pragma once

#include "ble_lifecycle_state.h"

#include <stddef.h>
#include <stdint.h>

using BleCommandSink = bool (*)(const uint8_t *bytes, size_t length);
using BleRouteResetSink = void (*)();

struct BleTransportStatus {
    bool radio_running;
    bool host_synced;
    bool advertising;
    bool connected;
    bool authorized;
    bool owner_present;
    bool pairing_window_open;
    uint32_t connect_count;
    uint32_t disconnect_count;
    uint32_t rx_byte_count;
    uint32_t rx_line_count;
    uint32_t rx_drop_count;
    uint32_t rx_oversize_count;
    uint32_t command_count;
    uint32_t command_queue_high_water;
    uint32_t command_latency_p95_ms;
    uint32_t command_latency_p99_ms;
    uint32_t reconnect_count;
    uint32_t tx_byte_count;
    uint32_t tx_reply_drop_count;
    uint32_t tx_event_drop_count;
    uint32_t security_reject_count;
    uint32_t allocation_failure_count;
    uint32_t start_failure_count;
    uint32_t last_start_error_stage;
    int32_t last_start_error_code;
};

bool ble_transport_init(BleCommandSink command_sink,
                        BleRouteResetSink route_reset_sink);
void ble_transport_service(pm_ble_usb_state_t usb_state);
void ble_transport_suspend_for_usb_recovery();
void ble_transport_resume_after_usb_recovery();
void ble_transport_endpoint_memory_failure();
void ble_transport_reply_output(const uint8_t *bytes, size_t length);
void ble_transport_event_output(const uint8_t *bytes, size_t length);
BleTransportStatus ble_transport_status();
