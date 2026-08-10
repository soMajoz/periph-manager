#pragma once

#include <stdint.h>

#if defined(_MSC_VER) && !defined(__cplusplus)
typedef unsigned char bool;
#define false 0
#define true 1
#else
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    USB_STARTUP_RECOVERY_WAITING_FOR_TARGETS = 0,
    USB_STARTUP_RECOVERY_ROOT_PORT_OFF = 1,
    USB_STARTUP_RECOVERY_COMPLETE = 2,
} usb_startup_recovery_phase_t;

typedef enum {
    USB_STARTUP_RECOVERY_ACTION_NONE = 0,
    USB_STARTUP_RECOVERY_ACTION_POWER_OFF = 1,
    USB_STARTUP_RECOVERY_ACTION_POWER_ON = 2,
} usb_startup_recovery_action_t;

typedef struct {
    usb_startup_recovery_phase_t phase;
    uint32_t deadline_ticks;
    uint8_t attempts;
    uint32_t failures;
} usb_startup_recovery_state_t;

void usb_startup_recovery_init(usb_startup_recovery_state_t *state,
                               uint32_t now_ticks,
                               uint32_t enumeration_timeout_ticks);

usb_startup_recovery_action_t usb_startup_recovery_poll(
    usb_startup_recovery_state_t *state,
    uint32_t now_ticks,
    bool targets_ready,
    bool teardown_complete,
    uint32_t enumeration_timeout_ticks,
    uint32_t root_port_off_ticks,
    uint8_t maximum_attempts);

void usb_startup_recovery_action_result(
    usb_startup_recovery_state_t *state,
    usb_startup_recovery_action_t action,
    bool success,
    uint32_t now_ticks,
    uint32_t enumeration_timeout_ticks,
    uint32_t root_port_off_ticks);

bool usb_startup_recovery_complete(const usb_startup_recovery_state_t *state);
uint8_t usb_startup_recovery_attempts(const usb_startup_recovery_state_t *state);
uint32_t usb_startup_recovery_failures(const usb_startup_recovery_state_t *state);

#ifdef __cplusplus
}
#endif
