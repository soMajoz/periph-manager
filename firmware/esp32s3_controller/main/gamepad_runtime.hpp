#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "apex_runtime.hpp"

extern "C" {
#include "apex_look_translator.h"
#include "hid_keyboard_state.h"
#include "pm_gamepad_link.h"
#include "pm_gamepad_mapping.h"
}

enum gamepad_runtime_mode_t : uint8_t {
    GAMEPAD_RUNTIME_MODE_MOUSE = 0,
    GAMEPAD_RUNTIME_MODE_JOYSTICK = 1,
};

enum gamepad_runtime_transition_t : uint8_t {
    GAMEPAD_RUNTIME_TRANSITION_NONE = 0,
    GAMEPAD_RUNTIME_TRANSITION_TO_JOYSTICK,
    GAMEPAD_RUNTIME_TRANSITION_TO_MOUSE,
};

enum gamepad_runtime_tx_kind_t : uint8_t {
    GAMEPAD_RUNTIME_TX_NONE = 0,
    GAMEPAD_RUNTIME_TX_MOUSE,
    GAMEPAD_RUNTIME_TX_KEYBOARD,
    GAMEPAD_RUNTIME_TX_GAMEPAD,
};

enum : uint32_t {
    /* Well below the RP2040's 100 ms stale-link safety timeout. */
    GAMEPAD_RUNTIME_KEEPALIVE_MS = 20,
    // Mouse mode normally has no D5 traffic. While XInput is disabled this
    // slower presence heartbeat makes an independently rebooted RP2040
    // converge back to HID-only enumeration.
    GAMEPAD_RUNTIME_PRESENCE_KEEPALIVE_MS = 100,
};

struct gamepad_runtime_tx_frame_t {
    gamepad_runtime_tx_kind_t kind;
    uint32_t token;
    bool safety_neutral;
    uint8_t mouse_buttons;
    pm_hid_keyboard_report_t keyboard;
    uint8_t gamepad_frame[PM_GAMEPAD_FRAME_SIZE];
};

struct gamepad_runtime_t {
    pm_gamepad_mapping_t mapping;
    pm_gamepad_physical_t physical;
    pm_gamepad_state_t generated;
    pm_gamepad_state_t effective;
    pm_gamepad_state_t release_state;
    pm_gamepad_mailbox_t mailbox;
    pm_hid_keyboard_report_t physical_keyboard;
    gamepad_runtime_mode_t mode;
    gamepad_runtime_transition_t transition;
    uint8_t transition_stage;
    uint16_t sequence;
    uint32_t next_output_token;
    uint32_t last_keepalive_ms;
    apex_look_translator_t look_translator;
    int16_t physical_look_x;
    int16_t physical_look_y;
    gamepad_runtime_tx_frame_t inflight_frame;
    bool inflight;
    bool retry_pending;
    bool inflight_uses_mailbox;
    bool inflight_uses_release;
    bool wheel_release_pending;
    bool release_pending;
    bool keepalive_clock_known;
    bool inventory_layer_active;
    bool xinput_enabled;
};

void gamepad_runtime_init(gamepad_runtime_t *runtime, bool joystick);
bool gamepad_runtime_set_mode(gamepad_runtime_t *runtime, bool joystick);
bool gamepad_runtime_set_mapping(gamepad_runtime_t *runtime,
                                 const pm_gamepad_mapping_t *mapping);
bool gamepad_runtime_on_keyboard(gamepad_runtime_t *runtime,
                                 const pm_hid_keyboard_report_t *report,
                                 bool disconnect);
bool gamepad_runtime_on_mouse(gamepad_runtime_t *runtime,
                              uint8_t buttons,
                              int32_t x, int32_t y,
                              int32_t wheel, int32_t pan,
                              bool disconnect);
bool gamepad_runtime_set_generated_layer(gamepad_runtime_t *runtime,
                                         const pm_gamepad_state_t *generated);
bool gamepad_runtime_set_apex_layer(gamepad_runtime_t *runtime,
                                    const ApexGamepadOutput *output);
bool gamepad_runtime_set_inventory_layer(gamepad_runtime_t *runtime,
                                         bool active);
// Queues a neutral barrier carrying the requested USB-presence bit. The
// RP2040 then performs the actual disconnect/re-enumeration.
bool gamepad_runtime_set_xinput_enabled(gamepad_runtime_t *runtime,
                                        bool enabled);
bool gamepad_runtime_legacy_passthrough_enabled(
    const gamepad_runtime_t *runtime);
bool gamepad_runtime_has_pending_tx(const gamepad_runtime_t *runtime);
bool gamepad_runtime_service(gamepad_runtime_t *runtime, uint32_t now_ms);
bool gamepad_runtime_take_tx_frame(gamepad_runtime_t *runtime,
                                   gamepad_runtime_tx_frame_t *frame);
bool gamepad_runtime_complete_tx_frame(gamepad_runtime_t *runtime,
                                       uint32_t token, bool success);
