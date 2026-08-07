#pragma once

#include <stddef.h>
#include <stdint.h>

struct HostBridgeStatus {
    bool ready;
    bool mouse_active;
    uint8_t address;
    uint8_t interface_number;
    uint8_t button_count;
    uint32_t event_count;
    uint32_t last_event;
};

using LegacyMotionCallback = bool (*)(int32_t x, int32_t y);
using ProtocolOutputCallback = void (*)(const uint8_t *bytes, size_t length);

enum class StateProtocolRoute : uint8_t {
    Rp2040,
    DirectUart,
};

// The PM1 protocol stores its canonical state on the ESP32 only and never
// formats an existing LittleFS partition.
bool state_protocol_init();
// Commands can arrive through either the direct ESP32 UART/COM port
// or the RP2040 link.  Replies always return through the originating route.
void state_protocol_start(LegacyMotionCallback legacy_motion_callback);
void state_protocol_process_line(const uint8_t *bytes, size_t length,
                                 StateProtocolRoute route,
                                 ProtocolOutputCallback output_callback);
// Event frames use a dedicated output path so unsolicited traffic never
// blocks the command-response queue (or the USB HID callback).
void state_protocol_set_event_output(StateProtocolRoute route,
                                      ProtocolOutputCallback output_callback);
// Drop a transport's subscription when the RP2040 link is reset.  The next
// SUBSCRIBE EVENTS starts from the current cursor and receives one fresh
// snapshot instead of replaying fragments queued for a dead HID session.
void state_protocol_reset_route(StateProtocolRoute route);
void state_protocol_cancel_route(StateProtocolRoute route);
// Marks an in-memory state transition.  The actual event frame is emitted by
// a non-USB task so the HID callback never blocks on UART/HID back-pressure.
void state_protocol_mark_runtime_changed();
void state_protocol_mark_parameter_changed(const char *key, const char *value);
void state_protocol_mark_metadata_changed(const char *changed);
void state_protocol_mark_host_changed();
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
