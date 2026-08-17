#pragma once

#include <stddef.h>
#include <stdint.h>

extern "C" {
#include "pm_gamepad_mapping.h"
}

struct HostBridgeStatus {
    bool ready;
    bool mouse_active;
    uint8_t address;
    uint8_t interface_number;
    uint8_t button_count;
    uint32_t event_count;
    uint32_t last_event;
    bool keyboard_active;
    uint8_t keyboard_address;
    uint8_t keyboard_interface_number;
    uint32_t keyboard_report_count;
    uint8_t keyboard_source_count;
    uint32_t bloody_boot_raw_report_count;
    uint32_t bloody_nkro_raw_report_count;
    uint32_t bloody_boot_transfer_error_count;
    uint32_t bloody_nkro_transfer_error_count;
    uint32_t device_attach_count;
    uint32_t device_detach_count;
    uint32_t open_failure_count;
    uint32_t start_failure_count;
    uint32_t transfer_error_count;
    uint32_t transfer_recovery_success_count;
    uint32_t transfer_recovery_failure_count;
    uint32_t mouse_report_count;
    uint32_t mouse_queue_drop_count;
    uint32_t keyboard_queue_drop_count;
    uint32_t keyboard_supersede_drop_count;
    uint32_t keyboard_stale_event_count;
    uint32_t kbd_raw_e_press_count;
    uint32_t kbd_norm_e_press_count;
    uint32_t mouse_queue_high_water;
    uint32_t keyboard_queue_high_water;
    uint32_t unsupported_report_count;
    uint32_t unsupported_interface_count;
    uint32_t maximum_report_age_us;
    uint8_t startup_recovery_phase;
    uint8_t startup_recovery_attempt_count;
    uint32_t startup_recovery_failure_count;
    uint32_t runtime_root_recovery_count;
    uint32_t root_port_power_off_count;
    uint8_t usb_preinit_line_state;
    bool dedicated_hid_tx_to_rp_ready;
    bool dedicated_hid_link_ready;
    uint32_t dedicated_hid_probe_attempt_count;
    uint8_t keyboard_led_state;
    uint8_t keyboard_led_out_endpoint;
    uint32_t keyboard_led_update_count;
    uint32_t keyboard_led_apply_count;
    uint32_t keyboard_led_failure_count;
    uint32_t internal_heap_bytes;
    uint32_t largest_internal_block_bytes;
    uint32_t dma_heap_bytes;
    uint32_t external_heap_bytes;
    bool ble_radio_running;
    bool ble_host_synced;
    bool ble_advertising;
    bool ble_connected;
    bool ble_authorized;
    bool ble_owner_present;
    bool ble_pairing_window_open;
    uint32_t ble_connect_count;
    uint32_t ble_disconnect_count;
    uint32_t ble_rx_byte_count;
    uint32_t ble_rx_line_count;
    uint32_t ble_rx_drop_count;
    uint32_t ble_rx_oversize_count;
    uint32_t ble_command_count;
    uint32_t ble_command_queue_high_water;
    uint32_t ble_command_latency_p95_ms;
    uint32_t ble_command_latency_p99_ms;
    uint32_t ble_reconnect_count;
    uint32_t ble_tx_byte_count;
    uint32_t ble_tx_reply_drop_count;
    uint32_t ble_tx_event_drop_count;
    uint32_t ble_security_reject_count;
    uint32_t ble_allocation_failure_count;
    uint32_t ble_start_failure_count;
    uint32_t ble_last_start_error_stage;
    int32_t ble_last_start_error_code;
    uint32_t reset_reason;
};

using LegacyMotionCallback = bool (*)(int32_t x, int32_t y);
using ProtocolOutputCallback = void (*)(const uint8_t *bytes, size_t length);
using state_protocol_input_mode_apply_fn = bool (*)(bool joystick,
                                                    void *context);
using state_protocol_gamepad_mapping_apply_fn = bool (*)(
    const pm_gamepad_mapping_t *mapping, void *context);
using state_protocol_gamepad_usb_bind_apply_fn = bool (*)(
    const char *bind, void *context);
using state_protocol_joystick_enabled_apply_fn = void (*)(bool enabled);

enum class StateProtocolRoute : uint8_t {
    Rp2040,
    DirectUart,
    Ble,
    Count,
};

constexpr size_t STATE_PROTOCOL_ROUTE_COUNT =
    static_cast<size_t>(StateProtocolRoute::Count);

// The PM1 protocol stores its canonical state on the ESP32 only and never
// formats an existing LittleFS partition.
bool state_protocol_init();
void state_protocol_apply_initial_state();
// Commands can arrive through direct ESP32 UART/COM or the RP2040 link.
// Replies always return through the origin.
void state_protocol_start(LegacyMotionCallback legacy_motion_callback);
bool state_protocol_input_mode_is_joystick();
bool state_protocol_joystick_is_enabled();
void state_protocol_set_input_mode_apply_callback(
    state_protocol_input_mode_apply_fn callback, void *context);
void state_protocol_set_gamepad_mapping_apply_callback(
    state_protocol_gamepad_mapping_apply_fn callback, void *context);
void state_protocol_set_gamepad_usb_bind_apply_callback(
    state_protocol_gamepad_usb_bind_apply_fn callback, void *context);
void state_protocol_set_joystick_enabled_callback(
    state_protocol_joystick_enabled_apply_fn callback);
void state_protocol_store_joystick_enabled(bool enabled);
bool state_protocol_copy_gamepad_mapping(pm_gamepad_mapping_t *mapping);
void state_protocol_process_line(const uint8_t *bytes, size_t length,
                                 StateProtocolRoute route,
                                 ProtocolOutputCallback output_callback);
// Event frames use a dedicated output path so unsolicited traffic never
// blocks the command-response queue (or the USB HID callback).
void state_protocol_set_event_output(StateProtocolRoute route,
                                      ProtocolOutputCallback output_callback);
// Drop a transport's subscription when the RP2040 link is reset.  The next
// The opaque event-subscription opcode starts from the current cursor and receives one fresh
// snapshot instead of replaying fragments queued for a dead HID session.
void state_protocol_reset_route(StateProtocolRoute route);
void state_protocol_cancel_route(StateProtocolRoute route);
// Marks an in-memory state transition.  The actual event frame is emitted by
// a non-USB task so the HID callback never blocks on UART/HID back-pressure.
void state_protocol_mark_runtime_changed();
void state_protocol_mark_parameter_changed(const char *key, const char *value);
void state_protocol_mark_metadata_changed(const char *changed);
void state_protocol_mark_host_changed();
// Offers a physical key-down/mouse-button edge to an armed controller-side
// binding capture. The event is copied and emitted later by the background
// task.
void state_protocol_capture_physical_binding(uint8_t usage, const char *label);
void state_protocol_capture_physical_source(uint16_t source);
void state_protocol_flush_events();
// Profile files and their hot parameters can take seconds to parse on
// LittleFS. Context commands only schedule the reload; a low-priority
// firmware task performs it without blocking PM1 command replies.
void state_protocol_process_pending_profile_reload();
// Persists an execution-state change raised by the physical mouse callback.
// This path has no desktop dependency.
void state_protocol_store_macro_enabled(bool enabled);
void state_protocol_store_active_profile(const char *profile);
// Flushes coalesced hot-runtime persistence from a non-USB task context.
// The USB HID callback only updates an in-memory pending value so profile
// switching and pause binds never wait on an NVS flash commit.
void state_protocol_flush_runtime_persistence();

// Controller-owned context used by the composite output router.
const char *state_protocol_active_game();
bool state_protocol_input_mode_is_joystick();

// Implemented by the USB Host bridge and used for the PM1 H command.
HostBridgeStatus host_bridge_status();
