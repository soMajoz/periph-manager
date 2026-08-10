#include "usb_startup_recovery_state.h"

#include <stddef.h>

static bool deadline_reached(uint32_t now_ticks, uint32_t deadline_ticks)
{
    return (int32_t)(now_ticks - deadline_ticks) >= 0;
}

void usb_startup_recovery_init(usb_startup_recovery_state_t *state,
                               uint32_t now_ticks,
                               uint32_t enumeration_timeout_ticks)
{
    if (state == NULL) return;
    state->phase = USB_STARTUP_RECOVERY_WAITING_FOR_TARGETS;
    state->deadline_ticks = now_ticks + enumeration_timeout_ticks;
    state->attempts = 0;
    state->failures = 0;
}

usb_startup_recovery_action_t usb_startup_recovery_poll(
    usb_startup_recovery_state_t *state,
    uint32_t now_ticks,
    bool targets_ready,
    bool teardown_complete,
    uint32_t enumeration_timeout_ticks,
    uint32_t root_port_off_ticks,
    uint8_t maximum_attempts)
{
    (void)enumeration_timeout_ticks;
    (void)root_port_off_ticks;
    if (state == NULL || state->phase == USB_STARTUP_RECOVERY_COMPLETE) {
        return USB_STARTUP_RECOVERY_ACTION_NONE;
    }
    if (state->phase == USB_STARTUP_RECOVERY_WAITING_FOR_TARGETS) {
        if (targets_ready) {
            state->phase = USB_STARTUP_RECOVERY_COMPLETE;
            return USB_STARTUP_RECOVERY_ACTION_NONE;
        }
        if (!deadline_reached(now_ticks, state->deadline_ticks)) {
            return USB_STARTUP_RECOVERY_ACTION_NONE;
        }
        if (state->attempts >= maximum_attempts) {
            state->phase = USB_STARTUP_RECOVERY_COMPLETE;
            return USB_STARTUP_RECOVERY_ACTION_NONE;
        }
        return USB_STARTUP_RECOVERY_ACTION_POWER_OFF;
    }
    if (state->phase == USB_STARTUP_RECOVERY_ROOT_PORT_OFF &&
        teardown_complete && deadline_reached(now_ticks, state->deadline_ticks)) {
        return USB_STARTUP_RECOVERY_ACTION_POWER_ON;
    }
    return USB_STARTUP_RECOVERY_ACTION_NONE;
}

void usb_startup_recovery_action_result(
    usb_startup_recovery_state_t *state,
    usb_startup_recovery_action_t action,
    bool success,
    uint32_t now_ticks,
    uint32_t enumeration_timeout_ticks,
    uint32_t root_port_off_ticks)
{
    if (state == NULL) return;
    if (action == USB_STARTUP_RECOVERY_ACTION_POWER_OFF) {
        if (state->attempts != UINT8_MAX) ++state->attempts;
        if (success) {
            state->phase = USB_STARTUP_RECOVERY_ROOT_PORT_OFF;
            state->deadline_ticks = now_ticks + root_port_off_ticks;
        } else {
            if (state->failures != UINT32_MAX) ++state->failures;
            state->phase = USB_STARTUP_RECOVERY_WAITING_FOR_TARGETS;
            state->deadline_ticks = now_ticks + enumeration_timeout_ticks;
        }
    } else if (action == USB_STARTUP_RECOVERY_ACTION_POWER_ON) {
        if (success) {
            state->phase = USB_STARTUP_RECOVERY_WAITING_FOR_TARGETS;
            state->deadline_ticks = now_ticks + enumeration_timeout_ticks;
        } else {
            if (state->failures != UINT32_MAX) ++state->failures;
            // A failed ON must retry ON rather than consume another OFF cycle.
            // The attempt budget limits re-enumeration cycles, not the action
            // required to leave the root port usable.
            state->phase = USB_STARTUP_RECOVERY_ROOT_PORT_OFF;
            state->deadline_ticks = now_ticks + root_port_off_ticks;
        }
    }
}

bool usb_startup_recovery_complete(const usb_startup_recovery_state_t *state)
{
    return state != NULL && state->phase == USB_STARTUP_RECOVERY_COMPLETE;
}

uint8_t usb_startup_recovery_attempts(const usb_startup_recovery_state_t *state)
{
    return state == NULL ? 0 : state->attempts;
}

uint32_t usb_startup_recovery_failures(const usb_startup_recovery_state_t *state)
{
    return state == NULL ? 0 : state->failures;
}
