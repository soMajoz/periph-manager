#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t desired_mask;
    uint32_t desired_generation;
    uint32_t submitted_generation;
    bool desired_valid;
    bool enabled;
    bool write_in_progress;
    bool health_pending;
} pm_hid_keyboard_led_mailbox_t;

void pm_hid_keyboard_led_mailbox_init(pm_hid_keyboard_led_mailbox_t *mailbox);

// Replaces the pending value instead of queueing stale intermediate LED states.
// Returns true only when the desired state actually changed.
bool pm_hid_keyboard_led_mailbox_update(pm_hid_keyboard_led_mailbox_t *mailbox,
                                        uint8_t led_mask);

// Reports whether a newer coalesced state is waiting to be submitted. This is
// a read-only query so a caller can establish a safe USB transaction boundary
// before claiming the generation with try_begin().
bool pm_hid_keyboard_led_mailbox_has_pending(
    const pm_hid_keyboard_led_mailbox_t *mailbox);

// Any later healthy input report acknowledges that the keyboard's interrupt-IN
// path survived the previous Output report. keys_down is retained in the API so
// callers can pass an already-computed state without changing their hot path.
void pm_hid_keyboard_led_mailbox_observe_input(
    pm_hid_keyboard_led_mailbox_t *mailbox, bool keys_down);

// Claims the current coalesced value for one nonblocking state-machine step.
// The caller must not stop the interrupt-IN endpoint before submitting it.
bool pm_hid_keyboard_led_mailbox_try_begin(
    pm_hid_keyboard_led_mailbox_t *mailbox, uint8_t *led_mask,
    uint32_t *generation);

void pm_hid_keyboard_led_mailbox_finish(
    pm_hid_keyboard_led_mailbox_t *mailbox, uint32_t generation, bool success);

// Returns true only when this is the first transfer error correlated with an
// LED write. Physical LED forwarding is then disabled until reconnect.
bool pm_hid_keyboard_led_mailbox_on_transfer_error(
    pm_hid_keyboard_led_mailbox_t *mailbox);

// Keeps the latest desired value and allows a newly connected keyboard to send
// it immediately.
void pm_hid_keyboard_led_mailbox_reconnect(
    pm_hid_keyboard_led_mailbox_t *mailbox);

#ifdef __cplusplus
}
#endif
