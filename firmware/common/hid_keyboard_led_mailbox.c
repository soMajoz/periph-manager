#include "hid_keyboard_led_mailbox.h"

#include <stddef.h>
#include <string.h>

enum {
    PM_HID_KEYBOARD_LED_MASK = 0x1F,
};

void pm_hid_keyboard_led_mailbox_init(pm_hid_keyboard_led_mailbox_t *mailbox)
{
    if (mailbox == NULL) {
        return;
    }
    memset(mailbox, 0, sizeof(*mailbox));
    mailbox->enabled = true;
}

bool pm_hid_keyboard_led_mailbox_update(pm_hid_keyboard_led_mailbox_t *mailbox,
                                        uint8_t led_mask)
{
    if (mailbox == NULL) {
        return false;
    }
    led_mask &= PM_HID_KEYBOARD_LED_MASK;
    if (mailbox->desired_valid && mailbox->desired_mask == led_mask) {
        return false;
    }
    mailbox->desired_mask = led_mask;
    mailbox->desired_valid = true;
    ++mailbox->desired_generation;
    if (mailbox->desired_generation == 0) {
        mailbox->desired_generation = 1;
        mailbox->submitted_generation = 0;
    }
    return true;
}

bool pm_hid_keyboard_led_mailbox_has_pending(
    const pm_hid_keyboard_led_mailbox_t *mailbox)
{
    return mailbox != NULL && mailbox->enabled && mailbox->desired_valid &&
           !mailbox->write_in_progress &&
           mailbox->desired_generation != mailbox->submitted_generation;
}

void pm_hid_keyboard_led_mailbox_observe_input(
    pm_hid_keyboard_led_mailbox_t *mailbox, bool keys_down)
{
    (void)keys_down;
    if (mailbox == NULL) {
        return;
    }
    if (!mailbox->write_in_progress) {
        mailbox->health_pending = false;
    }
}

bool pm_hid_keyboard_led_mailbox_try_begin(
    pm_hid_keyboard_led_mailbox_t *mailbox, uint8_t *led_mask,
    uint32_t *generation)
{
    if (mailbox == NULL || led_mask == NULL || generation == NULL ||
        !mailbox->enabled || !mailbox->desired_valid ||
        mailbox->write_in_progress ||
        mailbox->desired_generation == mailbox->submitted_generation) {
        return false;
    }
    mailbox->write_in_progress = true;
    mailbox->health_pending = true;
    *led_mask = mailbox->desired_mask;
    *generation = mailbox->desired_generation;
    return true;
}

void pm_hid_keyboard_led_mailbox_finish(
    pm_hid_keyboard_led_mailbox_t *mailbox, uint32_t generation, bool success)
{
    if (mailbox == NULL) {
        return;
    }
    mailbox->write_in_progress = false;
    if (success && mailbox->enabled) {
        mailbox->submitted_generation = generation;
        return;
    }
    mailbox->enabled = false;
    mailbox->health_pending = false;
}

bool pm_hid_keyboard_led_mailbox_on_transfer_error(
    pm_hid_keyboard_led_mailbox_t *mailbox)
{
    if (mailbox == NULL || !mailbox->enabled ||
        (!mailbox->write_in_progress && !mailbox->health_pending)) {
        return false;
    }
    mailbox->enabled = false;
    mailbox->write_in_progress = false;
    mailbox->health_pending = false;
    return true;
}

void pm_hid_keyboard_led_mailbox_reconnect(
    pm_hid_keyboard_led_mailbox_t *mailbox)
{
    if (mailbox == NULL) {
        return;
    }
    mailbox->submitted_generation = 0;
    mailbox->enabled = true;
    mailbox->write_in_progress = false;
    mailbox->health_pending = false;
}
